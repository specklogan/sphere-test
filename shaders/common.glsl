// Shared by every shader: the frame uniforms, the ocean wave model, caustics and small noise helpers.
// FrameUniforms matches the C++ struct in src/Renderer.h (std140); the water part matches
// water::WaterUniforms in src/Water.h.

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view;        // rotation only: camera at the origin
    mat4 proj;        // reversed-Z, infinite far
    mat4 viewProj;    // proj * view
    vec4 sunDir;      // xyz = unit direction towards the sun
    vec4 sunColor;    // rgb = light, a = ambient strength
    vec4 skyColor;    // rgb = sky / fog colour, a = fog density
    vec4 cameraPos;   // xyz = camera position relative to the planet centre

    // Water. waves[2i] = (dir.xyz, k), waves[2i+1] = (amplitude, -, phase at camera, chop).
    vec4 waves[32];
    vec4 waterParams;  // x = time, y = camera underwater, z = camera depth below surface, w = total amplitude
    vec4 waterBasisU;  // xyz = d(lattice u)/d(position), w = camera u mod UV_PERIOD
    vec4 waterBasisV;  // xyz = d(lattice v)/d(position), w = camera v mod UV_PERIOD
    vec4 waterExtra;   // x = sea-level radius, y = 1 if the camera's water is open to the sky (0: a cave pool)
    vec4 waterWind;    // xy = wind direction (lattice u, v, unit), z = storminess 0..1, w = rain on the sea 0..1

    // Lighting: shadows, atmosphere, clouds (FrameUniforms in src/Renderer.h).
    mat4 cascadeVP[4];   // camera-relative position -> shadow map clip space, per cascade
    vec4 cascadeSplits;  // far view depth of each cascade
    vec4 cascadeTexel;   // world size of one shadow texel, per cascade
    vec4 viewport;       // xy = framebuffer size, zw = 1 / size
    vec4 atmoRadii;      // x = ground (sea-level) radius, y = top radius, z = camera altitude, w = aerial-perspective range
    vec4 rayleigh;       // rgb = scattering per block at sea level, w = scale height
    vec4 mie;            // x = scattering, y = extinction, z = scale height, w = asymmetry g
    vec4 ozone;          // rgb = absorption per block at the peak, w = peak altitude
    vec4 sunIllum;       // rgb = sun illuminance above the atmosphere, w = cos(sun angular radius)
    vec4 cloudShell;     // x = base altitude, y = top altitude, z = coverage, w = extinction per block
    vec4 windRow[3];     // planet-local -> cloud-field rotation, by rows
    vec4 cloudParams;    // x = detail drift, y = detail scale (1/blocks), z = cloud shadow strength, w = clouds on
    vec4 misc;           // x = exposure, y = frame counter, z = shadows on, w = daylight at the camera (0 night .. 1 day)
    vec4 detail;         // x = distant face-detail fade on, y = torch light count, z = bloom strength (0 = off), w = bloom threshold
    vec4 torchLights[32];  // xyz = camera-relative light position, w = intensity (flicker)

    // Sky bodies (src/SkyBodies.h): stars, moon, meteors.
    vec4 celestialRow[3];  // planet-local -> celestial (inertial) directions, by rows
    vec4 moonRow[3];       // planet-local -> moon body frame, by rows
    vec4 moonDir;          // xyz = camera -> moon, w = cos(angular radius)
    vec4 moonSunDir;       // xyz = moon -> sun, w = illuminated fraction
    vec4 moonIllum;        // rgb = moonlight illuminance above the atmosphere, w = earthshine
    vec4 moonTint;         // rgb = sunlight reaching the moon (lunar eclipse)
    vec4 skyParams;        // x = time (s, wrapped), y = star brightness, z = key light is the moon, w = meteor count
    vec4 meteors[8];       // per meteor: (start dir, progress 0..1), (end dir, brightness)

    // Terrain (GPU-driven: terrain.glsl, terrain_cull.comp).
    vec4 camHi;            // xyz = camera position (planet-local) as a float, the high part
    vec4 camLo;            // xyz = what that float misses of the true (double) position
    vec4 frustum[5];       // camera-relative planes (left, right, bottom, top, near), normalised, inside >= 0

    // Temporal reprojection (taa.comp, clouds_reconstruct.comp).
    mat4 prevViewProj;     // last frame's proj * view, unjittered
    vec4 taa;              // xy = jitter (NDC), z = TAA history valid, w = sharpen strength
    vec4 prevCamDelta;     // xyz = camera now - camera last frame, w = cloud history valid

    // Weather (src/Weather.h, weather.comp).
    vec4 frontBands[3];    // (cos, sin) of each zonal band's eastward turn for the weather fronts (bandCoord's 5 bands)
    vec4 weatherParams;    // x = front evolution offset, y = sin(sun declination), z = override mode, w = 1 + face to recompute
    vec4 weatherLocal;     // at the camera, smoothed: x = coverage, y = precipitation, z = snow fraction, w = type

    // Precipitation (precip.vert, rain_haze.frag).
    mat4 precipVP;         // camera-relative -> roof/cave occlusion map clip space (top-down, orthographic)
    vec4 precipBox;        // xy = camera lattice (u, v) mod 64, z = camera altitude, w = occlusion map valid
    vec4 precipParams;     // x = inner particles drawn, y = outer particles drawn, z = rate drawn for, w = splashes drawn

    // Weather systems (src/WeatherSystems.h) and lightning (src/Lightning.h).
    vec4 cloudBands[3];    // (cos, sin) of each zonal band's eastward turn for the cloud cells, two bands per vec4
    vec4 bandEdges;        // sin(latitude) of the four band boundaries, south to north
    vec4 cyclones[8];      // xyz = centre direction (planet frame), w = signed intensity (> 0: north, counter-clockwise)
    vec4 cycloneShape[8];  // x = radius (radians), y = eye radius (radians, 0: none), z = 1 if tropical, w = spin (radians)
    vec4 weatherLocal2;    // at the camera, smoothed: x = fog, y = wind 0..1, z = cloud overhead 0..1, w = cirrus
    vec4 weatherExtra;     // x = blizzard 0..1, y = fog base altitude (above sea level), z = cyclone count, w = bolt segments
    vec4 precipWind;       // xy = accumulated wind drift (lattice u, v, mod 64), zw = wind velocity (lattice blocks/s)
    vec4 lightning;        // xyz = camera-relative position of the latest flash, w = flash intensity there (0: none)
    vec4 lightningAmbient; // rgb = flash light on the scene at the camera (sky-lit surfaces), w = unused
    vec4 bolts[192];       // per bolt segment: (a.xyz camera-relative, half width), (b.xyz, brightness)

    // Sea spray (spray.vert).
    vec4 sprayParams;      // x = whitecap puffs drawn, y = shore puffs drawn, z = spindrift streaks drawn, w = unused
} frame;

// Lighting resources, filled by compute passes (see Renderer::recordCommands).
layout(set = 0, binding = 1) uniform sampler2D transmittanceLut;
layout(set = 0, binding = 2) uniform sampler2D multiScatterLut;
layout(set = 0, binding = 3) uniform sampler2D skyViewLut;
layout(set = 0, binding = 4) uniform sampler3D apScatterVolume;
layout(set = 0, binding = 5) uniform sampler3D apTransmitVolume;
layout(set = 0, binding = 6) uniform sampler2D irradianceLut;
layout(set = 0, binding = 7) uniform samplerCube cloudCoverage;
layout(set = 0, binding = 8) uniform sampler3D cloudDetail;
layout(set = 0, binding = 9) uniform sampler2DArrayShadow shadowMap;
layout(set = 0, binding = 10) uniform sampler2D cloudColorTex;  // half res, reconstructed: rgb = light, a = transmittance
layout(set = 0, binding = 11) uniform sampler2D cloudDepthTex;  // half res: x = cloud distance, y = scene view depth
// binding 12: block textures (mesh.frag)
layout(set = 0, binding = 13) uniform sampler2D skyViewMoonLut;  // sky-view LUT lit by the moon
layout(set = 0, binding = 14) uniform sampler2D bloomTex;        // half res, mip chain (bloom.comp)
layout(set = 0, binding = 15) uniform sampler2D taaHistoryPrev;  // full res: the other frame slot's TAA output
layout(set = 0, binding = 16) uniform sampler2D shaftsTex;       // half res: underwater light shafts, a = view depth
layout(set = 0, binding = 17) uniform samplerCube climateCube;    // static climate (Weather::buildClimateCube)
layout(set = 0, binding = 18) uniform samplerCube weatherCube;    // planet frame: coverage, type, precip rate, snow
layout(set = 0, binding = 19) uniform sampler2D cloudNewTex;      // clouds marched this frame (quarter of half res)
layout(set = 0, binding = 20) uniform sampler2D cloudNewDist;     // ... x = mean cloud distance, y = scene view depth
layout(set = 0, binding = 21) uniform sampler2D cloudHistPrev;    // last frame's reconstructed clouds (half res)
layout(set = 0, binding = 22) uniform sampler2D cloudHistPrevDist;  // ... x = cloud distance, y = scene view depth
layout(set = 0, binding = 23) uniform sampler2D precipOcclusion;    // top-down depth of roofs and ground (precipVP)
layout(set = 0, binding = 24) uniform samplerCube weatherCube2;   // planet frame: cirrus, fog, wind, lightning potential
// Ocean detail waves (ocean_detail.comp) over a tile of OCEAN_TILE blocks of lattice (u, v): rg = slope (per block,
// lattice u and v), b = height, a = slope variance of the waves too fine for that mip. And the foam they leave.
layout(set = 0, binding = 25) uniform sampler2D oceanDetailTex;
layout(set = 0, binding = 26) uniform sampler2D oceanFoamTex;
const int OCEAN_DETAIL_SIZE = 256;   // Renderer::kOceanDetailSize
const float OCEAN_TILE = 64.0;       // blocks; UV_PERIOD / OCEAN_TILE must be a whole number
const int OCEAN_DETAIL_WAVES = 64;

const int WAVE_COUNT = 16;  // water::kWaveCount: 4 swells, then two wind-sea slots of 6
const float UV_PERIOD = 1024.0;  // water::kUvPeriod
const float TAU = 6.28318530718;
const float WATER_IOR = 1.333;
const vec3 LIGHTNING_COLOR = vec3(0.78, 0.84, 1.0);  // a flash's light (bluish white)

// Light colours of the water body (linear).
const vec3 WATER_SHALLOW = vec3(0.05, 0.30, 0.33);
const vec3 WATER_DEEP = vec3(0.008, 0.045, 0.085);
const vec3 WATER_SCATTER = vec3(0.04, 0.32, 0.28);

// 0 for waves at or below minWavelength, 1 from twice that: keeps waves only where they are resolved.
float waveLodFade(float wavelength, float minWavelength) {
    return clamp(wavelength / minWavelength - 1.0, 0.0, 1.0);
}

struct WaveSample {
    float height;  // above the rest surface, blocks
    vec3 slope;    // tangential gradient of the height
    vec3 shift;    // Gerstner horizontal displacement
    float pinch;   // 0 = flat, ~1 = crest about to break (1 - Jacobian)
    float variance;  // slope variance of the waves faded out (too short to resolve): roughness for the lighting
};

// Sums the waves at camera-relative position rel, where up is the planet normal.
// Waves shorter than minWavelength are faded out (mesh or pixel resolution).
// warp (radians) bends the wave fronts: each wave gets its own mix of the two components, which breaks up
// the regular interference pattern at a distance. Zero reproduces the CPU and vertex-shader surface.
WaveSample sampleWaves(vec3 rel, vec3 up, float minWavelength, vec2 warp) {
    WaveSample s = WaveSample(0.0, vec3(0.0), vec3(0.0), 0.0, 0.0);
    for (int i = 0; i < WAVE_COUNT; ++i) {
        vec4 a = frame.waves[2 * i];
        vec4 b = frame.waves[2 * i + 1];
        float k = a.w;
        if (b.x <= 0.0) continue;
        float fade = waveLodFade(TAU / k, minWavelength);
        float ka = b.x * k;
        s.variance += 0.5 * ka * ka * (1.0 - fade);
        if (fade <= 0.0) continue;
        vec3 dirT = a.xyz - up * dot(a.xyz, up);
        float fi = float(i);
        float theta = k * dot(a.xyz, rel) + b.z + warp.x * sin(fi * 2.39) + warp.y * cos(fi * 2.39);
        float sn = sin(theta), cs = cos(theta);
        float amp = b.x * fade;
        s.height += amp * sn;
        s.slope += dirT * (amp * k * cs);
        s.shift += dirT * (b.w * fade / k * cs);
        s.pinch += b.w * fade * sn;
    }
    return s;
}

WaveSample sampleWaves(vec3 rel, vec3 up, float minWavelength) {
    return sampleWaves(rel, up, minWavelength, vec2(0.0));
}

// Ocean detail waves at world-anchored uv (waterUV). Two samples of the tile: one as it is, one smaller (2.5x) and
// turned by the integer rotation (3, 4) / 5, so the repeat never lines up and stays seamless where waterUV wraps.
// xy = slope per block (lattice u, v), z = height (blocks), w = slope variance of the waves too fine to see here.
// twoScales = false: only the first sample (lower water quality).
vec4 oceanDetail(vec2 uv, bool twoScales) {
    vec4 a = texture(oceanDetailTex, uv / OCEAN_TILE);
    vec4 r = vec4(a.xy * 0.85, a.z * 0.85, a.w * 0.72);
    if (twoScales) {
        // Texture coordinates (3u - 4v, 4u + 3v) / 128: the tile at 64 / 2.5 = 25.6 blocks.
        vec2 tb = vec2(3.0 * uv.x - 4.0 * uv.y, 4.0 * uv.x + 3.0 * uv.y) / 128.0;
        vec4 b = texture(oceanDetailTex, tb);
        // Chain rule back to (u, v): d(tb * 64)/d(uv) = M / 2, so slope_uv = (M / 2)^T * slope.
        vec2 sb = vec2(3.0 * b.x + 4.0 * b.y, -4.0 * b.x + 3.0 * b.y) * 0.5;
        const float wB = 0.4;  // the same steepness as the first sample
        r += vec4(sb * wB, b.z * wB / 2.5, b.w * 6.25 * wB * wB);
    }
    return r;
}

// World-anchored 2D coordinates (lattice blocks, wrapped every UV_PERIOD) of a camera-relative position.
vec2 waterUV(vec3 rel) {
    return vec2(frame.waterBasisU.w + dot(rel, frame.waterBasisU.xyz),
                frame.waterBasisV.w + dot(rel, frame.waterBasisV.xyz));
}

// Value noise over waterUV(rel) * scale: the lattice wraps every UV_PERIOD * scale cells to stay seamless
// where waterUV wraps, so UV_PERIOD * scale must be a whole number.
float hash12(vec2 p, float period) {
    p = mod(p, period);
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float valueNoise(vec2 uv, float scale) {
    float period = UV_PERIOD * scale;
    vec2 p = uv * scale;
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i, period), hash12(i + vec2(1, 0), period), u.x),
               mix(hash12(i + vec2(0, 1), period), hash12(i + vec2(1, 1), period), u.x), u.y);
}

// Two octaves of value noise in [0, 1].
float fbm2(vec2 uv, float scale) {
    return valueNoise(uv, scale) * 0.65 + valueNoise(uv + 13.7 / scale, scale * 2.0) * 0.35;
}

// One layer of caustic lines: a domain-warped sine lattice, `period` blocks per cell. UV_PERIOD / period
// must be an integer so the pattern stays continuous across the wrap in waterUV.
float causticLayer(vec2 p, float period, float t, float sharpness) {
    vec2 q = p * (TAU / period);
    vec2 w = q;
    for (int n = 0; n < 3; ++n) {
        float fn = float(n);
        w = q + 0.55 * vec2(sin(w.y * 2.0 + t * 0.8 + fn * 1.3), sin(w.x * 2.0 - t * 0.65 + fn * 2.1));
    }
    float v = sin(w.x * 3.0) + sin(w.y * 3.0) + sin((w.x - w.y) * 2.0 + t * 0.3);
    return pow(1.0 - clamp(abs(v) * 0.55, 0.0, 1.0), sharpness);
}

// Caustics over waterUV coordinates; size scales the pattern (1 or 2). The two layers are slid around by
// large noise so their lattices never line up the same way twice.
float caustics(vec2 uv, float t, float sharpness, float size) {
    vec2 drift = vec2(valueNoise(uv, 1.0 / (32.0 * size)), valueNoise(uv + 7.3, 1.0 / (32.0 * size))) * 9.0 * size;
    return causticLayer(uv + drift, 16.0 * size, t, sharpness) * 0.65 +
           causticLayer(uv - drift * 0.7 + 17.0, 12.8 * size, t * 1.13, sharpness) * 0.55;
}

// Zonal wind bands (src/WeatherSystems.h): from south to north the polar easterlies, westerlies, trade winds (both
// hemispheres, about the thermal equator), westerlies, polar easterlies. Each band turns rigidly about the spin
// axis (+y), so nothing shears inside a band; across a boundary the two bands' fields are blended.
// Returns 0..4: the band, plus the blend towards the next one. y = sin(latitude).
float bandCoord(float y) {
    const float W = 0.03;
    vec4 e = frame.bandEdges;
    return smoothstep(e.x - W, e.x + W, y) + smoothstep(e.y - W, e.y + W, y) + smoothstep(e.z - W, e.z + W, y) +
           smoothstep(e.w - W, e.w + W, y);
}
vec2 cloudBandCS(int i) { vec4 r = frame.cloudBands[i >> 1]; return (i & 1) == 0 ? r.xy : r.zw; }
vec2 frontBandCS(int i) { vec4 r = frame.frontBands[i >> 1]; return (i & 1) == 0 ? r.xy : r.zw; }
// Where a point now was before its band turned east by the angle with (cos, sin) cs: the field's lookup position.
vec3 unturn(vec3 p, vec2 cs) { return vec3(cs.x * p.x - cs.y * p.z, p.y, cs.y * p.x + cs.x * p.z); }

// Interleaved gradient noise, for dithering ray-march start points.
float ign(vec2 pixel) {
    return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

// Direction sunlight travels after entering the water (points down when the sun is up).
vec3 refractedSun(vec3 up) {
    vec3 r = refract(-frame.sunDir.xyz, up, 1.0 / WATER_IOR);
    return dot(r, r) > 0.0 ? r : -up;
}

// Sun visible from this spot of the planet (0 at night), as in the terrain shader.
float daylightAt(vec3 up) {
    return smoothstep(-0.08, 0.06, dot(up, frame.sunDir.xyz));
}

// Camera-relative view ray of a screen position (ndc in [-1, 1]), scaled to view depth 1, as in fullscreen.vert.
vec3 viewRayFromNdc(vec2 ndc) {
    vec3 viewRay = vec3(ndc.x / frame.proj[0][0], ndc.y / frame.proj[1][1], -1.0);
    return inverse(mat3(frame.view)) * viewRay;  // view may carry the undistort stretch
}

// Screen uv (0..1) in last frame's view of a camera-relative position now (w = 1) or a direction (w = 0, the
// sky). Returns false behind last frame's camera.
bool reprojectToPrev(vec4 rel, out vec2 uv) {
    vec4 clip = frame.prevViewProj * (rel.w > 0.0 ? vec4(rel.xyz + frame.prevCamDelta.xyz, 1.0) : rel);
    uv = (clip.xy / max(clip.w, 1e-6)) * 0.5 + 0.5;
    return clip.w > 1e-6;
}

// Overcast skies: the clear-sky ambient (skyIrradiance) under a layer of cloud is dimmer and greyer. weather is
// the weather cube at the lit point (coverage, type, precipitation, snow).
vec3 overcastAmbient(vec3 skyLight, vec4 weather) {
    float cover = smoothstep(0.35, 1.0, weather.r + weather.b * 0.3);
    float lum = dot(skyLight, vec3(0.2126, 0.7152, 0.0722));
    vec3 grey = mix(skyLight, vec3(lum), 0.75 * cover);
    return grey * (1.0 - 0.45 * cover);
}

// Distance from the camera of the scene point behind a reversed-Z depth value (infinite far: 0 = sky).
float viewDepthFromDepth(float d) {
    return d > 0.0 ? frame.proj[3][2] / d : 1e8;
}

// Torch light: warm, bright close up and falling off steeply, gone by TORCH_RANGE blocks (Minecraft's torch
// reaches about 13). Tuned against the night exposure, where torches matter; by day they barely show.
const vec3 TORCH_COLOR = vec3(1.0, 0.70, 0.42) * 0.35;
const float TORCH_RANGE = 13.0;

// Light from the torches near the camera. No occlusion: light only reaches surfaces that face the torch at least
// side-on, so the far side of a wall stays dark, but it can still reach round a corner.
vec3 torchLight(vec3 relPos, vec3 N) {
    vec3 sum = vec3(0.0);
    int count = int(frame.detail.y);
    for (int i = 0; i < count; ++i) {
        vec3 d = frame.torchLights[i].xyz - relPos;
        float dist2 = dot(d, d);
        if (dist2 >= TORCH_RANGE * TORCH_RANGE) continue;
        float dist = sqrt(dist2);
        // Inverse-square-like core, windowed to reach exactly zero at the range.
        float window = 1.0 - (dist2 * dist2) / (TORCH_RANGE * TORCH_RANGE * TORCH_RANGE * TORCH_RANGE);
        float falloff = window * window / (1.0 + 0.45 * dist2);
        float facing = clamp(dot(N, d / max(dist, 1e-3)) * 0.6 + 0.4, 0.0, 1.0);
        sum += falloff * facing * frame.torchLights[i].w;
    }
    return sum * TORCH_COLOR;
}
