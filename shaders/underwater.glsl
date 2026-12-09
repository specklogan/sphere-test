// Underwater light, shared by underwater.frag (fog, full res) and underwater_shafts.comp (light shafts, half
// res). Requires common.glsl, atmosphere.glsl and clouds.glsl.

const int SHAFT_STEPS = 12;
const float SHAFT_RANGE = 48.0;
const float FOG_DENSITY_SURFACE = 0.05;   // per block, just under the surface
const float FOG_DENSITY_DEEP = 0.22;      // reached far down
const float FOG_DEPTH_SCALE = 40.0;       // blocks of depth to get ~63% of the way there
const vec3 EXTINCTION = vec3(0.16, 0.06, 0.045);  // per block, for light reaching a point from the surface

struct UnderwaterLight {
    vec3 up;
    float camDepth;
    vec3 sun;         // sunlight at the surface above the camera (0 in a cave pool)
    float daylight;
    vec3 Lw;          // direction of the refracted sunlight
    float cosUp;
    float fogDensity;
    float lightLeft;
    float open;       // 1 if the water is open to the sky
};

UnderwaterLight underwaterLight() {
    UnderwaterLight u;
    u.up = normalize(frame.cameraPos.xyz);
    u.camDepth = max(frame.waterParams.z, 0.0);
    // Sunlight at the surface above the camera: through the atmosphere and the clouds.
    vec3 surfacePoint = u.up * frame.waterExtra.x;
    u.sun = frame.sunIllum.rgb / PI * sunTransmittance(0.0, dot(u.up, frame.sunDir.xyz)) *
            cloudShadow(surfacePoint, frame.sunDir.xyz);
    u.daylight = max(u.sun.r, max(u.sun.g, u.sun.b));
    u.Lw = refractedSun(u.up);
    u.cosUp = max(-dot(u.Lw, u.up), 0.2);
    // In a cave pool there is no daylight: no shafts.
    u.open = frame.waterExtra.y;
    u.sun *= u.open;
    u.daylight *= u.open;
    // The deeper the camera, the thicker the water and the less light reaches it.
    float deepness = 1.0 - exp(-u.camDepth / FOG_DEPTH_SCALE);
    u.fogDensity = mix(FOG_DENSITY_SURFACE, FOG_DENSITY_DEEP, deepness);
    u.lightLeft = exp(-u.camDepth * 0.075);
    return u;
}

// The march is most of the underwater cost. It adds nothing at night (sun is 0), or when every sample is so deep
// that the light reaching it is below 1/1000 (samples are at least camDepth - SHAFT_RANGE deep, and
// depth / cosUp >= depth). Uniform per frame, so no divergence.
bool shaftsVisible(UnderwaterLight u) {
    return u.daylight > 0.0 && (u.camDepth - SHAFT_RANGE) * EXTINCTION.z < 6.9;
}

// Light shafts along the view ray up to dist: at each sample, the caustic pattern where sunlight entered the
// surface. Samples along one sunbeam see the same spot, which draws the shafts.
vec3 shaftLight(UnderwaterLight u, vec3 dir, float dist, float jitter) {
    float range = min(dist, SHAFT_RANGE);
    float stepLen = range / float(SHAFT_STEPS);
    float t = frame.waterParams.x;
    vec3 shafts = vec3(0.0);
    for (int i = 0; i < SHAFT_STEPS; ++i) {
        float s = (float(i) + jitter) * stepLen;
        vec3 p = dir * s;
        float depth = u.camDepth - dot(p, u.up);
        if (depth <= 0.0) continue;
        vec3 atSurface = p - u.Lw * (depth / u.cosUp);
        float beam = caustics(waterUV(atSurface), t * 0.6, 2.0, 2.0);
        vec3 reach = exp(-EXTINCTION * (depth / u.cosUp) - u.fogDensity * s);
        shafts += beam * reach;
    }
    // Forward scattering: shafts glow brightest when looking towards the sun.
    float phase = 0.35 + 1.8 * pow(max(dot(dir, -u.Lw), 0.0), 6.0);
    return shafts * stepLen * phase * 0.05 * u.sun * vec3(0.55, 0.9, 1.0);
}
