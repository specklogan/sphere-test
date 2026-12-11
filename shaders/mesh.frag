#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "atmosphere.glsl"
#include "clouds.glsl"
#include "shadows.glsl"

layout(location = 0) in vec3 inRelPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor;
layout(location = 3) in vec2 inUV;
layout(location = 4) flat in int inLayer;
layout(location = 5) in vec3 inSmoothNormal;
layout(location = 6) in vec4 inFarColor;
layout(location = 7) flat in int inTorch;
layout(location = 8) in float inSky;
layout(location = 9) flat in int inPlant;
layout(location = 10) flat in int inCutout;
layout(location = 11) flat in int inSubmerged;
layout(location = 12) in float inBlockLight;
// Terrain cube faces: the four corners' AO codes (x, 2 bits each), darkness (y) and block light (z) bytes, and
// w = 1 to blend them bilinearly at inQuadST instead of using the per-triangle interpolated values above, which
// crease along the quad's diagonal wherever the corners do not form a plane.
layout(location = 13) flat in uvec4 inCorners;
layout(location = 14) in vec2 inQuadST;

// Block textures (sRGB). a = tint mask: where 1, the texture is multiplied by the vertex colour (biome tint).
layout(set = 0, binding = 12) uniform sampler2DArray blockTextures;

layout(push_constant) uniform Push {
    mat4 model;
    vec4 color;
} pc;

layout(location = 0) out vec4 outColor;

// The solid pipelines compile the cut-out path (its discard) away, so their fragments keep early depth testing;
// only the cut-out terrain pipeline (leaves and plants) has it.
layout(constant_id = 0) const bool CUTOUT_PASS = true;

const float GROUND_ALBEDO = 0.25;
const float AMBIENT_BOOST = 1.6;
// Distant face-detail fade, in blocks per pixel: starts where a block is ~7 px across, done at ~2.5 px.
const float DETAIL_FADE_START = 0.15;
const float DETAIL_FADE_END = 0.4;

const float FLAME_EMISSION = 2.5;  // radiance of the flame texels
// Light left with no sky light at all, so enclosed rooms are nearly but not quite pitch black by day. In display
// units (divided by the exposure); gone at night (daylight()), when everything unlit is pitch black.
const float CAVE_AMBIENT = 0.02;
// Lava, in display units (divided by the exposure) like CAVE_AMBIENT, so it looks the same by day and night: the
// glow of its own faces, and the light it floods into the caves around it (block light, as Minecraft's 15).
const float LAVA_EMISSION = 1.6;
const vec3 LAVA_LIGHT = vec3(1.0, 0.48, 0.16) * 1.6;

// Bilinear blend of four corner values packed one per byte (corners counter-clockwise from (0, 0)).
float bilinearBytes(uint packed, uint shift, uint mask, vec2 st) {
    vec4 c = vec4((uvec4(packed) >> (uvec4(0u, 1u, 2u, 3u) * shift)) & mask);
    return mix(mix(c.x, c.y, st.x), mix(c.w, c.z, st.x), st.y);
}

void main() {
    float aoIn = inColor.a, skyIn = inSky, blockIn = inBlockLight;
    if (inCorners.w != 0u) {
        vec2 st = clamp(inQuadST, 0.0, 1.0);
        aoIn = bilinearBytes(inCorners.x, 2u, 3u, st) / 3.0;
        skyIn = clamp(1.0 - bilinearBytes(inCorners.y, 8u, 0xffu, st) / 120.0, 0.0, 1.0);
        blockIn = clamp(bilinearBytes(inCorners.z, 8u, 0xffu, st) / 120.0, 0.0, 1.0);
    }
    vec3 P = inRelPos + frame.cameraPos.xyz;  // planet-local
    float r = length(P);
    vec3 localUp = P / r;

    // Past a few pixels per block a staircase's faces can no longer be resolved, and their alternating lit tops,
    // dark sides, AO corners and differing textures alias into moire stripes. Fade them into the slope they
    // approximate: shade with the smoothed terrain normal, drop the per-corner AO and give every face of a column
    // one colour (mipmapping the lighting and the faces, in effect). Blocks per pixel from distance alone, so
    // every face of a step fades together.
    float dist = length(inRelPos);
    float blocksPerPixel = dist * 2.0 / (abs(frame.proj[1][1]) * frame.viewport.y);
    float fade = frame.detail.x * smoothstep(DETAIL_FADE_START, DETAIL_FADE_END, blocksPerPixel);
    vec3 smoothN = normalize(inSmoothNormal);
    vec3 faceN = normalize(inNormal);

    vec3 albedo = inColor.rgb;
    float emissive = 0.0;
    float alpha = 1.0;
    if (CUTOUT_PASS && inCutout == 1) {
        // Cut-out (plants and leaves): alpha is coverage. Sharpened to about a pixel wide so that, with alpha-to-coverage under MSAA,
        // edges are antialiased instead of blurred; without MSAA it is a plain alpha test.
        vec4 tex = texture(blockTextures, vec3(inUV, float(inLayer)));
        alpha = clamp((tex.a - 0.5) / max(fwidth(tex.a), 1e-4) + 0.5, 0.0, 1.0);
        if (alpha < 0.02) discard;
        albedo = tex.rgb * inColor.rgb;
    } else if (inLayer >= 0) {
        vec4 tex = texture(blockTextures, vec3(inUV, float(inLayer)));
        // On a torch the mask marks the flame instead of a tint.
        emissive = inTorch == 1 ? tex.a : 0.0;
        albedo = tex.rgb * (inTorch != 0 ? vec3(1.0) : mix(vec3(1.0), inColor.rgb, tex.a));
    }
    // One colour per column (see farColors in ChunkMesher.cpp).
    albedo = mix(albedo, inFarColor.rgb, fade * inFarColor.a);
    albedo *= pc.color.rgb;
    if (pc.color.a > 0.5) {  // emissive (crosshair)
        outColor = vec4(albedo, 1.0);
        return;
    }
    if (inTorch == 2) {  // lava: lit by itself only
        vec3 glow = albedo * LAVA_EMISSION / frame.misc.x;
        if (frame.waterParams.y < 0.5) glow = applyAerialPerspective(glow, gl_FragCoord.xy * frame.viewport.zw, dist);
        outColor = vec4(glow, 1.0);
        return;
    }
    // Plants are thin and drawn from both sides: lit as the ground they stand on, with the planet's up.
    if (inPlant == 1) faceN = smoothN = localUp;

    vec3 N = normalize(mix(faceN, smoothN, fade));
    vec3 L = frame.sunDir.xyz;
    float h = r - groundRadius();
    float sunMu = dot(localUp, L);

    // Sunlight through the atmosphere (reddens near the horizon, zero on the night side), the clouds and
    // the shadow maps. Shadow lookups are skipped where the surface faces away from the sun anyway.
    float ao = mix(mix(0.45, 1.0, aoIn), 1.0, fade);
    // Sky light (flood-filled in ChunkMesher) to brightness with Minecraft's curve: steep, so light dies off
    // quickly round corners and down tunnels. It also guards sunlight against shadow-map leaks deep inside.
    float skyVis = skyIn / (4.0 - 3.0 * skyIn);
    float sunGuard = smoothstep(0.0, 0.2, skyIn);
    // The shadow maps belong to the key light: the sun, or the moon once the sun has set.
    bool moonKey = keyLightIsMoon();
    float NdotL = max(dot(N, L), 0.0);
    vec3 sunT = sunTransmittance(h, sunMu);
    float visibility = 0.0;
    if (NdotL > 0.0 && max(sunT.r, max(sunT.g, sunT.b)) > 0.0)
        visibility = (moonKey ? 1.0 : sunShadow(inRelPos, N, NdotL)) * cloudShadow(P, L);
    vec3 sunLight = frame.sunIllum.rgb / PI * sunT * visibility;
    vec3 direct = NdotL * sunLight * mix(0.7, 1.0, ao) * sunGuard;

    // Moonlight: the same model, scaled by the phase (zero by day: moonIllum fades in after sunset).
    vec3 Lm = frame.moonDir.xyz;
    float moonMu = dot(localUp, Lm);
    float NdotLm = max(dot(N, Lm), 0.0);
    vec3 moonDirect = vec3(0.0);
    vec3 moonT = vec3(0.0);
    if (dot(frame.moonIllum.rgb, vec3(1.0)) > 0.0) {
        moonT = sunTransmittance(h, moonMu);
        if (NdotLm > 0.0 && max(moonT.r, max(moonT.g, moonT.b)) > 0.0) {
            float moonVis = (moonKey ? sunShadow(inRelPos, N, NdotLm) : 1.0) * cloudShadow(P, Lm);
            moonDirect = NdotLm * frame.moonIllum.rgb / PI * moonT * moonVis * mix(0.7, 1.0, ao) * sunGuard;
        }
    }

    // Under the sea: sunlight is filtered by the water above (reds go first) and focused into caustics. Only for
    // faces looking into water: dry caves below sea level are lit as usual (by what little sky reaches them).
    float depth = frame.waterExtra.x - r;
    if (inSubmerged == 1 && depth > 0.05) {  // margin: float precision of the radius at 42k blocks
        vec3 Lw = refractedSun(localUp);
        float cosUp = max(-dot(Lw, localUp), 0.2);
        vec3 transmit = exp(-vec3(0.30, 0.08, 0.05) * (depth / cosUp));
        direct = max(dot(N, -Lw), 0.0) * sunLight * mix(0.7, 1.0, ao) * transmit * sunGuard;
        moonDirect *= exp(-vec3(0.30, 0.08, 0.05) * depth);

        float reach = (1.0 - smoothstep(60.0, 140.0, dist)) * (1.0 - smoothstep(10.0, 40.0, depth));
        if (reach > 0.0) {
            vec3 atSurface = inRelPos - Lw * (depth / cosUp);
            float c = caustics(waterUV(atSurface), frame.waterParams.x, 5.0, 1.0);
            direct += direct * c * 2.2 * reach;
        }
    }

    // Indirect light: the sky from above, light bounced off the ground from below, blended by how the
    // surface faces. Boosted a little, standing in for the bounces between blocks that are not simulated.
    // Under cloud the sky's light is dimmer and greyer (the weather where this point is).
    vec3 skyLight = overcastAmbient(skyIrradiance(h, sunMu) + moonSkyIrradiance(h, moonMu),
                                    textureLod(weatherCube, frame.cameraPos.xyz + inRelPos, 0.0));
    vec3 groundLight = GROUND_ALBEDO * (frame.sunIllum.rgb / PI * sunT * max(sunMu, 0.0) +
                                        frame.moonIllum.rgb / PI * moonT * max(moonMu, 0.0) + skyLight);
    vec3 ambient = (mix(groundLight, skyLight, dot(N, localUp) * 0.5 + 0.5) * AMBIENT_BOOST) * skyVis
                 + vec3(CAVE_AMBIENT * daylight() / frame.misc.x)
                 + frame.lightningAmbient.rgb * (max(dot(N, localUp), 0.0) * 0.6 + 0.4) * skyVis;  // lightning
    // A torch is lit by its own flame as if at the light's centre.
    vec3 torches = inTorch == 1 ? TORCH_COLOR : torchLight(inRelPos, N);
    float blockVis = blockIn / (4.0 - 3.0 * blockIn);
    torches += LAVA_LIGHT * blockVis / frame.misc.x;
    vec3 color = albedo * (ambient * ao + direct + moonDirect + torches * ao) + albedo * emissive * FLAME_EMISSION;

    // Aerial perspective (off underwater, where the underwater pass applies its own fog).
    if (frame.waterParams.y < 0.5)
        color = applyAerialPerspective(color, gl_FragCoord.xy * frame.viewport.zw, dist);
    outColor = vec4(color, alpha);
}
