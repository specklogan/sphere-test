// Physically based atmosphere at game scale, after Hillaire 2020 ("A Scalable and Production Ready Sky and
// Atmosphere Rendering Technique"). Requires common.glsl.
//
// Heights are altitudes above sea level in blocks. The planet radius is ~41.7k blocks, so r^2 is ~1.7e9:
// differences of squared radii are always formed from altitude differences, never by subtracting squares,
// or the horizon would jitter by whole blocks.
//
// Units: the LUTs are computed with the sun illuminance in frame.sunIllum (pi at full strength), so sky
// radiance and a lit surface (albedo * E / pi) share one scale with the terrain shader, whose direct light is
// albedo * transmittance * N.L.

const float PI = 3.14159265359;
const float OZONE_HALF_WIDTH = 1500.0;

const vec2 TRANSMITTANCE_SIZE = vec2(256.0, 64.0);
const vec2 MULTISCATTER_SIZE = vec2(32.0, 32.0);
const vec2 SKYVIEW_SIZE = vec2(192.0, 108.0);
const vec2 IRRADIANCE_SIZE = vec2(64.0, 16.0);
const float AP_SIZE = 32.0;

float groundRadius() { return frame.atmoRadii.x; }

// Daylight at the camera, 0 (night) .. 1 (day): fades out the small display-space light floors (caves, cave
// water), so that at night only the moon, torches and lava give light. There is no starlight or airglow.
float daylight() { return frame.misc.w; }
float topAltitude() { return frame.atmoRadii.y - frame.atmoRadii.x; }

// Texel-centre remapping, so LUT edges are sampled at texel centres.
vec2 unitToSubUv(vec2 uv, vec2 size) { return (uv + 0.5 / size) * (size / (size + 1.0)); }
vec2 subUvToUnit(vec2 uv, vec2 size) { return (uv - 0.5 / size) * (size / (size - 1.0)); }

// Ray from altitude h with cos(zenith angle) mu against the sphere at altitude hs: (near, far) distances
// along the ray, negative behind the start, or (-1, -1) when it misses.
vec2 raySphere(float h, float mu, float hs) {
    float R = groundRadius();
    float r = R + h;
    float c = (h - hs) * (2.0 * R + h + hs);  // r^2 - rs^2
    float b = r * mu;
    float disc = b * b - c;
    if (disc < 0.0) return vec2(-1.0);
    float s = sqrt(disc);
    float q = b >= 0.0 ? -(b + s) : -(b - s);  // the root without cancellation
    float other = q != 0.0 ? c / q : 0.0;
    return vec2(min(q, other), max(q, other));
}

// Cos of the angle below which a ray from altitude h hits the sea-level sphere.
float horizonCos(float h) {
    float R = groundRadius();
    return -sqrt(max(h * (2.0 * R + h), 0.0)) / (R + h);
}

// --- Medium --------------------------------------------------------------------------------------------

struct Medium {
    vec3 rayleigh;    // Rayleigh scattering
    float mie;        // Mie scattering
    vec3 extinction;  // total
};

Medium sampleMedium(float h) {
    float hc = max(h, 0.0);
    Medium m;
    m.rayleigh = frame.rayleigh.rgb * exp(-hc / frame.rayleigh.w);
    float mieDensity = exp(-hc / frame.mie.z);
    m.mie = frame.mie.x * mieDensity;
    vec3 ozone = frame.ozone.rgb * max(0.0, 1.0 - abs(hc - frame.ozone.w) / OZONE_HALF_WIDTH);
    m.extinction = m.rayleigh + vec3(frame.mie.y * mieDensity) + ozone;
    return m;
}

float rayleighPhase(float c) { return 3.0 / (16.0 * PI) * (1.0 + c * c); }

float cornetteShanksPhase(float g, float c) {
    float g2 = g * g;
    float k = 3.0 / (8.0 * PI) * (1.0 - g2) / (2.0 + g2);
    return k * (1.0 + c * c) / pow(max(1.0 + g2 - 2.0 * g * c, 1e-4), 1.5);
}

float hgPhase(float g, float c) {
    float g2 = g * g;
    return (1.0 - g2) / (4.0 * PI * pow(max(1.0 + g2 - 2.0 * g * c, 1e-4), 1.5));
}

// --- Transmittance LUT (Bruneton parametrization) ---------------------------------------------------------

vec2 transmittanceUv(float h, float mu) {
    float R = groundRadius(), Rt = frame.atmoRadii.y;
    float H = sqrt((Rt - R) * (Rt + R));
    float rho = sqrt(max(h * (2.0 * R + h), 0.0));
    float r = R + h;
    float disc = (Rt - r) * (Rt + r) + r * r * mu * mu;
    float d = max(0.0, -r * mu + sqrt(max(disc, 0.0)));
    float dMin = Rt - r, dMax = rho + H;
    return vec2((d - dMin) / max(dMax - dMin, 1e-3), rho / H);
}

void transmittanceParams(vec2 uv, out float h, out float mu) {
    float R = groundRadius(), Rt = frame.atmoRadii.y;
    float H = sqrt((Rt - R) * (Rt + R));
    float rho = H * uv.y;
    float r = sqrt(rho * rho + R * R);
    h = rho * rho / (r + R);
    float dMin = Rt - r, dMax = rho + H;
    float d = dMin + uv.x * (dMax - dMin);
    mu = d == 0.0 ? 1.0 : (H * H - rho * rho - d * d) / (2.0 * r * d);
    mu = clamp(mu, -1.0, 1.0);
}

// Transmittance from altitude h along cos-zenith mu to the top of the atmosphere (ignores the ground).
vec3 transmittanceToTop(float h, float mu) {
    h = clamp(h, 0.0, topAltitude());
    return texture(transmittanceLut, unitToSubUv(transmittanceUv(h, mu), TRANSMITTANCE_SIZE)).rgb;
}

// Sunlight reaching altitude h with the sun at cos-zenith mu, relative to sunIllum: zero in the planet's
// shadow, faded over the sun's disc as it sets.
vec3 sunTransmittance(float h, float mu) {
    float edge = horizonCos(max(h, 0.0));
    float fade = smoothstep(edge - 0.012, edge + 0.012, mu);
    if (fade <= 0.0) return vec3(0.0);
    return transmittanceToTop(h, mu) * fade;
}

vec3 multiScatter(float h, float mu) {
    vec2 uv = vec2(mu * 0.5 + 0.5, clamp(h / topAltitude(), 0.0, 1.0));
    return texture(multiScatterLut, unitToSubUv(uv, MULTISCATTER_SIZE)).rgb;
}

// Sky light on a horizontal surface at altitude h, as the radiance of a white Lambertian surface (E / pi), per
// unit illuminance of a light at cos-zenith mu (the LUT is linear in the light's strength).
vec3 unitSkyIrradiance(float h, float mu) {
    vec2 uv = vec2(mu * 0.5 + 0.5, sqrt(clamp(h / topAltitude(), 0.0, 1.0)));
    return texture(irradianceLut, unitToSubUv(uv, IRRADIANCE_SIZE)).rgb;
}

// Sky light from the sunlit sky, and from the moonlit one (moonMu: the moon's cos-zenith).
vec3 skyIrradiance(float h, float sunMu) { return unitSkyIrradiance(h, sunMu) * frame.sunIllum.rgb; }
vec3 moonSkyIrradiance(float h, float moonMu) {
    if (dot(frame.moonIllum.rgb, vec3(1.0)) <= 0.0) return vec3(0.0);
    return unitSkyIrradiance(h, moonMu) * frame.moonIllum.rgb;
}

// The light that owns the shadow maps and lights the clouds: the sun by day, the moon once the sun has set.
bool keyLightIsMoon() { return frame.skyParams.z > 0.5; }

// --- Single + multiple scattering along a ray ----------------------------------------------------------------

// Integrates in-scattered light and transmittance along pos + dir * [t0, t1], pos planet-centred.
// Samples are spread quadratically (denser near t0). sunDir is the unit direction to the light (sun or moon),
// illum its illuminance above the atmosphere.
void integrateScattering(vec3 pos, vec3 dir, vec3 sunDir, vec3 illum, float t0, float t1, int steps,
                         inout vec3 lum, inout vec3 trans) {
    float c = dot(dir, sunDir);
    float phaseR = rayleighPhase(c);
    float phaseM = cornetteShanksPhase(frame.mie.w, c);
    float R = groundRadius();
    float prev = t0;
    for (int i = 0; i < steps; ++i) {
        float f = float(i + 1) / float(steps);
        float t = t0 + (t1 - t0) * f * f;
        float dt = t - prev;
        vec3 p = pos + dir * (prev + 0.5 * dt);
        prev = t;
        float r = length(p);
        float h = r - R;
        float sunMu = dot(p, sunDir) / r;
        Medium m = sampleMedium(h);
        vec3 sunT = sunTransmittance(h, sunMu);
        vec3 scatter = sunT * (m.rayleigh * phaseR + m.mie * phaseM) + multiScatter(h, sunMu) * (m.rayleigh + m.mie);
        vec3 S = illum * scatter;
        vec3 stepT = exp(-m.extinction * dt);
        vec3 Sint = (S - S * stepT) / max(m.extinction, vec3(1e-9));
        lum += trans * Sint;
        trans *= stepT;
    }
}

// Distance range of a ray inside the atmosphere, stopping at the ground. False if it misses entirely.
bool atmosphereSegment(float h, float mu, out float t0, out float t1) {
    vec2 top = raySphere(h, mu, topAltitude());
    if (top.y < 0.0) return false;
    t0 = max(top.x, 0.0);
    t1 = top.y;
    vec2 ground = raySphere(h, mu, 0.0);
    if (ground.x > 0.0) t1 = min(t1, ground.x);
    return t1 > t0;
}

// --- Sky-view LUT (latitude/longitude around the camera, finer near the horizon) -----------------------------

vec2 skyViewUv(float h, float viewMu, float lightViewCos) {
    float R = groundRadius();
    float vHorizon = sqrt(max(h * (2.0 * R + h), 0.0));
    float beta = acos(clamp(vHorizon / (R + h), -1.0, 1.0));
    float zenithHorizonAngle = PI - beta;
    float viewAngle = acos(clamp(viewMu, -1.0, 1.0));
    vec2 uv;
    if (viewAngle < zenithHorizonAngle) {
        float coord = 1.0 - sqrt(max(1.0 - viewAngle / zenithHorizonAngle, 0.0));
        uv.y = coord * 0.5;
    } else {
        float coord = sqrt(clamp((viewAngle - zenithHorizonAngle) / beta, 0.0, 1.0));
        uv.y = coord * 0.5 + 0.5;
    }
    uv.x = sqrt(clamp(-lightViewCos * 0.5 + 0.5, 0.0, 1.0));
    return unitToSubUv(uv, SKYVIEW_SIZE);
}

void skyViewParams(vec2 uv, float h, out float viewMu, out float lightViewCos) {
    uv = subUvToUnit(uv, SKYVIEW_SIZE);
    float R = groundRadius();
    float vHorizon = sqrt(max(h * (2.0 * R + h), 0.0));
    float beta = acos(clamp(vHorizon / (R + h), -1.0, 1.0));
    float zenithHorizonAngle = PI - beta;
    float viewAngle;
    if (uv.y < 0.5) {
        float coord = 1.0 - 2.0 * uv.y;
        coord = 1.0 - coord * coord;
        viewAngle = zenithHorizonAngle * coord;
    } else {
        float coord = uv.y * 2.0 - 1.0;
        viewAngle = zenithHorizonAngle + beta * coord * coord;
    }
    viewMu = cos(viewAngle);
    float x = clamp(uv.x, 0.0, 1.0);
    lightViewCos = -(x * x * 2.0 - 1.0);
}

// Radiance from a sky-view LUT built around the light direction L.
vec3 skyViewLookup(sampler2D lut, vec3 dir, vec3 L) {
    vec3 up = normalize(frame.cameraPos.xyz);
    float mu = dot(dir, up);
    vec3 dirH = dir - up * mu;
    vec3 lightH = L - up * dot(L, up);
    float lightViewCos = 1.0;
    if (dot(dirH, dirH) > 1e-8 && dot(lightH, lightH) > 1e-8) lightViewCos = dot(normalize(dirH), normalize(lightH));
    return texture(lut, skyViewUv(frame.atmoRadii.z, mu, lightViewCos)).rgb;
}

// Sky radiance seen from the camera along a camera-relative direction: the sunlit plus the moonlit sky (no discs).
vec3 skyRadiance(vec3 dir) {
    vec3 sky = skyViewLookup(skyViewLut, dir, frame.sunDir.xyz);
    if (dot(frame.moonIllum.rgb, vec3(1.0)) > 0.0) sky += skyViewLookup(skyViewMoonLut, dir, frame.moonDir.xyz);
    return sky;
}

// Transmittance from the camera to space along a camera-relative direction; 0 if the ray hits the planet.
vec3 viewTransmittance(vec3 dir) {
    float h = frame.atmoRadii.z;
    float mu = dot(dir, normalize(frame.cameraPos.xyz));
    if (raySphere(h, mu, 0.0).x > 0.0) return vec3(0.0);
    if (h < topAltitude()) return transmittanceToTop(h, mu);
    vec2 top = raySphere(h, mu, topAltitude());
    if (top.x <= 0.0) return vec3(1.0);  // misses the atmosphere
    vec3 entry = frame.cameraPos.xyz + dir * top.x;
    return transmittanceToTop(topAltitude(), dot(dir, normalize(entry)));
}

// --- Aerial perspective ------------------------------------------------------------------------------------

// Light scattered in front of (sunlit and moonlit haze), and transmittance to, a scene point at distance dist
// behind screen position screenUv (0..1). Slices are spaced quadratically up to atmoRadii.w.
void aerialPerspective(vec2 screenUv, float dist, out vec3 inscatter, out vec3 transmit) {
    float w = sqrt(clamp(dist / frame.atmoRadii.w, 0.0, 1.0));
    vec3 uvw = vec3(screenUv, w);
    inscatter = texture(apScatterVolume, uvw).rgb;
    transmit = texture(apTransmitVolume, uvw).rgb;
    float fade = clamp(w * (2.0 * AP_SIZE), 0.0, 1.0);  // below the first slice centre: towards nothing
    inscatter *= fade;
    transmit = mix(vec3(1.0), transmit, fade);
}

vec3 applyAerialPerspective(vec3 color, vec2 screenUv, float dist) {
    vec3 inscatter, transmit;
    aerialPerspective(screenUv, dist, inscatter, transmit);
    return color * transmit + inscatter;
}
