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

// High water quality (waterExtra.w = 1): the scene under the water, copied before it draws (Renderer).
layout(set = 0, binding = 27) uniform sampler2D sceneColorCopy;
layout(set = 0, binding = 28) uniform sampler2D sceneDepthCopy;

float sceneViewDepth(vec2 uv) { return viewDepthFromDepth(textureLod(sceneDepthCopy, uv, 0.0).r); }

// Screen-space reflection: marches the camera-relative ray from origin along dir through the depth copy. Returns the
// scene colour it hits and its weight in w (0: no hit, use the sky).
vec4 traceReflection(vec3 origin, vec3 dir, float dist, float jitter) {
    float stepLen = max(0.4, dist * 0.015) * (0.75 + 0.5 * jitter);
    float prevT = 0.0, t = 0.0;
    for (int i = 0; i < 10; ++i) {
        t = prevT + stepLen;
        stepLen *= 1.7;
        vec4 clip = frame.viewProj * vec4(origin + dir * t, 1.0);
        if (clip.w < 0.1) break;
        vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
        float sceneZ = sceneViewDepth(uv);
        float behind = clip.w - sceneZ;
        // (Not the hand or the held item right at the camera: they are in the copy, but never in a reflection.)
        if (behind > 0.0 && sceneZ > 1.5) {
            if (behind > max(2.0, (t - prevT) * 1.5)) break;  // passed behind something thick: hidden from us
            // Refine between the last step in front and this one.
            float lo = prevT, hi = t;
            for (int r = 0; r < 3; ++r) {
                float mid = 0.5 * (lo + hi);
                vec4 c = frame.viewProj * vec4(origin + dir * mid, 1.0);
                if (c.w - sceneViewDepth(c.xy / c.w * 0.5 + 0.5) > 0.0) hi = mid;
                else lo = mid;
            }
            vec4 c = frame.viewProj * vec4(origin + dir * hi, 1.0);
            uv = c.xy / c.w * 0.5 + 0.5;
            vec2 edge = min(uv, 1.0 - uv);
            float w = smoothstep(0.0, 0.06, min(edge.x, edge.y)) * (1.0 - smoothstep(7.0, 9.5, float(i)));
            return vec4(textureLod(sceneColorCopy, uv, 0.0).rgb, w);
        }
        prevT = t;
    }
    return vec4(0.0);
}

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
    float quality = frame.waterExtra.z;  // 0 low, 1 medium, 2 high (Video Settings)
    float storm = frame.waterWind.z;      // the sea state, 0 calm .. 1 hurricane

    vec2 uv = waterUV(rel);
    float shallow = smoothstep(0.25, 3.0, inDepth) * inSurface;  // as in water.vert

    // Large, slowly drifting fields that vary the sea from place to place: how far the wave fronts bend, and how
    // rough the surface is, from glassy slicks (smooth, mirror-like) to rough wind patches. They break up the
    // regular interference of the wave set, which otherwise repeats across a wide view.
    vec2 drift = vec2(t * 0.11, t * 0.07);
    // (Each term is only evaluated where it has any weight: these noise lookups dominate the pass.)
    float bendAmount = smoothstep(30.0, 140.0, dist) * 2.5;
    vec2 bend = vec2(0.0);
    if (bendAmount > 0.0)
        bend = (vec2(fbm2(uv + drift, 1.0 / 64.0), fbm2(uv - drift + 91.0, 1.0 / 64.0)) - 0.5) * 2.0 * bendAmount;
    float macro = fbm2(uv - drift * 0.6 + 37.0 + bend * 9.0, 1.0 / 256.0);
    float roughness = mix(1.35, 0.55, macro);
    // Slicks: calm streaks where the wind barely touches the water. Fewer as the sea gets up.
    float slick = quality > 0.5 ? smoothstep(0.6, 0.78, macro) * (1.0 - smoothstep(0.25, 0.6, storm)) : 0.0;

    // Analytic waves at pixel resolution: a wave needs ~4 pixels (1.6e-3 rad per pixel at 70 deg / 900 px).
    float minWavelength = max(dist * 0.0065, 0.25);
    WaveSample w = sampleWaves(rel, up, minWavelength, bend);
    float detailMix = mix(1.0, roughness, smoothstep(20.0, 80.0, dist));
    vec3 fine = vec3(0.0);
    float fineVariance = 0.0;
    float fineHeight = 0.0;
    if (inSurface > 0.0) {
        // Detail waves from ocean_detail.comp: world-anchored, never repeating, filtered with distance (one sample of
        // the tile below high quality).
        vec4 d = oceanDetail(uv, quality > 1.5);
        float k = roughness * (1.0 - 0.8 * slick);
        fine = (frame.waterBasisU.xyz * d.x + frame.waterBasisV.xyz * d.y) * k;
        fineVariance = d.w * k * k;
        fineHeight = d.z * k;
    }
    vec3 slope = (w.slope * detailMix + fine) * mix(0.25, 1.0, shallow);

    // Rain on the sea: rings spreading from drops, near the camera.
    float rain = frame.waterWind.w * inSurface * (1.0 - smoothstep(25.0, 45.0, dist));
    if (rain > 0.01) {
        for (int layer = 0; layer < 2; ++layer) {
            vec2 p = uv * 1.6 + float(layer) * vec2(0.37, 0.71);
            vec2 cell = floor(p);
            float hsh = hash12(cell + float(layer) * 17.0, UV_PERIOD * 1.6);
            float age = fract(t * 1.3 + hsh * 7.0);
            vec2 centre = cell + 0.25 + 0.5 * vec2(hash12(cell + 3.1, UV_PERIOD * 1.6), hash12(cell + 7.7, UV_PERIOD * 1.6));
            vec2 off = p - centre;
            float r = length(off);
            float ring = r - age * 0.55;
            float wave = cos(ring * 38.0) * exp(-ring * ring * 160.0) * (1.0 - age) * step(hsh, 0.35 + 0.65 * rain);
            vec2 g = off / max(r, 1e-3) * wave * 0.35 * rain;
            slope += frame.waterBasisU.xyz * g.x + frame.waterBasisV.xyz * g.y;
        }
    }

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
    vec4 weatherHere = textureLod(weatherCube, frame.cameraPos.xyz + rel, 0.0);
    vec3 skyLight = overcastAmbient(skyIrradiance(h, sunMu) + moonSkyIrradiance(h, moonMu), weatherHere);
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

    // Body colour: shallow water is clear and green, deep water dark blue and opaque. Under an overcast sky the deep
    // sea turns steel grey; looking straight down, more of the light scattered up from inside the water shows.
    float depth = inDepth;
    float absorb = 1.0 - exp(-depth * 0.28);
    vec3 deepColor = mix(WATER_DEEP, vec3(0.018, 0.035, 0.045), clamp(weatherHere.r, 0.0, 1.0) * 0.7);
    float lookDown = clamp(dot(-V, up), 0.0, 1.0);
    vec3 body = mix(WATER_SHALLOW, deepColor, absorb) * mix(0.85, 1.12, lookDown * lookDown) *
                (ambient * 1.5 + sun * max(dot(up, L), 0.0) * 0.9 + moon * max(moonMu, 0.0) * 0.9);

    // Light scattering through the thin tops of crests, strongest when looking towards the sun: turquoise.
    float crestHeight = clamp((w.height + fineHeight * 2.0) / amplitude * 0.5 + 0.5, 0.0, 1.0);
    float scatter = (pow(max(dot(V, L), 0.0), 3.0) * 0.8 + 0.12) * crestHeight * crestHeight * (0.6 + 0.8 * storm);
    body += WATER_SCATTER * sun * scatter * shallow;

    float alpha = mix(0.3, 0.985, absorb);

    // Reflections: the sky, and the sun and moon through a rough surface. The roughness is the slope variance of
    // every wave too fine to resolve here (it grows with distance as the waves are filtered out), so the glitter path
    // widens naturally towards the horizon and in rough water, and narrows on slicks.
    vec3 Rs = R;
    float rUp = dot(Rs, up);
    if (rUp < 0.02) Rs = normalize(Rs + up * (0.02 - rUp));  // waves can reflect below the horizon: use the horizon sky
    vec3 sky = skyRadiance(Rs) * skyVis + LAVA_LIGHT * blockVis / frame.misc.x * 0.3;
    float variance = w.variance * detailMix * detailMix + fineVariance;
    float alpha2 = clamp(2.0 * variance + mix(0.004, 0.0012, slick), 0.0012, 0.25);  // Beckmann m^2
    float NdotV = max(dot(N, -V), 0.05);
    vec3 reflection = vec3(0.0);  // sun and moon highlights (sky after the screen-space reflection)
    if (dot(R, up) > 0.0) {
        vec3 H = normalize(L - V);
        float c = max(dot(N, H), 1e-3), c2 = c * c;
        float D = exp((c2 - 1.0) / (c2 * alpha2)) / (PI * alpha2 * c2 * c2);
        // Sun: irradiance pi * sun, microfacet D / (4 N.V). Scaled down a little and capped (bloom fireflies).
        reflection += sun * min(D * (PI * 0.25 * 0.5) / NdotV, 600.0);
        if (dot(moon, vec3(1.0)) > 0.0) {  // the moon's path of glitter across the sea
            vec3 Hm = normalize(Lm - V);
            float cm = max(dot(N, Hm), 1e-3), cm2 = cm * cm;
            float Dm = exp((cm2 - 1.0) / (cm2 * alpha2)) / (PI * alpha2 * cm2 * cm2);
            reflection += moon * min(Dm * (PI * 0.25 * 0.5) / NdotV, 600.0);
        }
    }

    // High quality: what the scene reflects (shores, trees, boats) and what is under the water, from the copies.
    bool sceneCopies = frame.waterExtra.w > 0.5;
    vec3 refracted = vec3(0.0);
    float thickness = depth;  // water the view passes through (blocks)
    if (sceneCopies) {
        if (F > 0.03 && dist < 450.0 && dot(R, up) > 0.0) {
            // Roughness: jitter the ray (TAA averages it).
            float n = fract(sin(dot(gl_FragCoord.xy + frame.misc.y * vec2(7.13, 3.71), vec2(12.9898, 78.233))) * 43758.5453);
            vec3 jitterDir = normalize(cross(R, up) + vec3(1e-5)) * (n - 0.5) * sqrt(alpha2) * 0.6;
            vec4 hit = traceReflection(rel + up * 0.05, normalize(R + jitterDir), dist, n);
            hit.w *= 1.0 - smoothstep(300.0, 450.0, dist);
            sky = mix(sky, hit.rgb, hit.w);
            reflection *= 1.0 - hit.w;  // the sun is behind what is reflected
        }
        // Refraction: the scene behind, bent a little by the surface, through the real thickness of water.
        vec2 suv = gl_FragCoord.xy * frame.viewport.zw;
        float fragZ = (frame.viewProj * vec4(rel, 1.0)).w;
        vec3 viewSlope = mat3(frame.view) * slope;
        vec2 ruv = suv + viewSlope.xy * vec2(1.0, -1.0) * 0.6 / max(fragZ, 1.0) * clamp(inDepth, 0.5, 4.0);
        float sceneZ = sceneViewDepth(ruv);
        if (sceneZ < fragZ) {  // the bent ray found something in front of the water: don't bend
            ruv = suv;
            sceneZ = sceneViewDepth(suv);
        }
        thickness = clamp((sceneZ - fragZ) * dist / max(fragZ, 1e-3), 0.0, 400.0);
        refracted = textureLod(sceneColorCopy, ruv, 0.0).rgb * exp(-thickness * vec3(0.32, 0.07, 0.045));
    }
    reflection += sky;

    // Foam: white crests where the Gerstner waves pinch, the lasting foam the detail waves leave behind them (streaks
    // of it in a storm), and bands rolling onto the shore with the swell.
    float crest = smoothstep(0.30, 0.62, w.pinch) * smoothstep(0.1, 0.5, w.height / amplitude) * shallow *
                  mix(0.35, 1.0, smoothstep(0.1, 0.7, storm));
    // With the scene copies, foam also forms wherever the water meets the ground or a block (its real depth there).
    float foamDepth = sceneCopies ? min(depth, thickness * lookDown + 0.25 * (1.0 - lookDown) * thickness) : depth;
    float shore = 1.0 - smoothstep(0.0, 1.8, foamDepth);
    float lasting = 0.0;
    if (quality > 0.5 && inSurface > 0.0) {
        float near = 1.0 - smoothstep(90.0, 220.0, dist);
        if (near > 0.0) lasting = texture(oceanFoamTex, uv / OCEAN_TILE).r * near * shallow;
    }
    float foam = 0.0;
    if ((crest > 0.0 || shore > 0.0 || lasting > 0.0) && inSurface > 0.0) {  // most of the sea has none
        float breakup = valueNoise(uv + vec2(t * 0.35, t * 0.2), 1.0) * 0.6 + valueNoise(uv - vec2(t * 0.3, 0.0), 2.0) * 0.4;
        float crestFoam = 0.0;
        if (crest > 0.0) {
            float whitecaps = smoothstep(0.38, 0.72, fbm2(uv + drift * 2.3 + 211.0, 1.0 / 64.0));
            crest *= mix(0.1, 1.0, max(whitecaps, storm * 0.7));
            crestFoam = smoothstep(0.35, 0.65, breakup + crest * 0.45) * crest;
        }
        // Lasting foam is lacy: fresh foam is solid, and as it decays bubbles open holes in it, so it thins into a
        // web of streaks rather than fading evenly.
        float bubbles = valueNoise(uv + 5.3, 3.0) * 0.55 + valueNoise(uv - 2.1, 7.0) * 0.45;
        float lastingFoam = smoothstep(bubbles - 0.12, bubbles + 0.12, lasting * 1.15 - 0.1) * 0.9;
        // Shore bands arrive in sets with the longest swell.
        float swell = sin(frame.waves[0].w * dot(frame.waves[0].xyz, rel) + frame.waves[1].z);
        float bands = smoothstep(0.45, 0.85, 0.5 + 0.5 * sin(foamDepth * 5.0 - t * 1.6 + breakup * 4.0)) *
                      (0.55 + 0.45 * max(swell, 0.0) * 2.0);
        float shoreFoam = shore * max(bands * smoothstep(0.3, 0.6, breakup), 1.0 - smoothstep(0.05, 0.35, foamDepth));
        foam = clamp(max(max(crestFoam, shoreFoam), lastingFoam) * inSurface, 0.0, 1.0);
    }
    // Beyond the lasting foam's range, a rough sea's whitecaps blend into a pale sheen.
    float farFoam = quality > 0.5 ? storm * storm * 0.22 * smoothstep(90.0, 260.0, dist) * shallow * roughness : 0.0;
    foam = max(foam, farFoam);
    vec3 foamColor = vec3(0.9, 0.95, 0.97) * (ambient * 2.0 + sun * max(dot(up, L), 0.0) * 0.9 +
                                              moon * max(moonMu, 0.0) * 0.9);

    // Premultiplied: transmitted body, then reflection on top (the reflection is not see-through).
    vec3 passthrough = vec3(0.0);  // the scene behind, already fogged for its own distance
    if (sceneCopies) {
        // The real thickness of water: clear in the shallows, opaque in the deep. The scene shows through what is left.
        alpha = mix(0.12, 0.985, 1.0 - exp(-thickness * 0.28));
        passthrough = refracted * (1.0 - alpha) * (1.0 - F) * (1.0 - foam);
    }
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
    if (sceneCopies) {
        color += passthrough;
        a = 1.0;  // the background is in the colour already
    }
    outColor = vec4(color, a);
}
