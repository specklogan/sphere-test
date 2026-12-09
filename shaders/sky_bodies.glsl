// What sits beyond the atmosphere: the sun's disc, the moon, stars, the Milky Way and meteors. Requires
// common.glsl, atmosphere.glsl and noise.glsl. Everything returns radiance above the atmosphere (the caller
// applies the view transmittance), in the same units as the sky.
//
// Anti-aliasing: discs, stars and meteor trails are all widened to at least about a pixel (pixelAngle()), so
// nothing shimmers as the sky turns.

float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

// Angle subtended by one pixel at the centre of the screen.
float pixelAngle() { return 2.0 / (abs(frame.proj[1][1]) * frame.viewport.y); }

// --- Atmospheric refraction ------------------------------------------------------------------------------------

// Refraction lifts whatever sits near the horizon by up to half a degree (Bennett's formula), more at the bottom
// of a disc than at its top, which squashes the setting sun and moon. Returns the true direction behind the
// apparent direction dir. Exaggerated a little: the game's discs are larger than the real ones.
const float REFRACTION_SCALE = 1.6;

vec3 unrefract(vec3 dir, vec3 up) {
    float h = frame.atmoRadii.z;
    if (h >= topAltitude()) return dir;
    float mu = dot(dir, up);
    float alt = degrees(asin(clamp(mu, -1.0, 1.0)));
    if (alt < -3.0 || alt > 25.0) return dir;
    float a = max(alt, -1.5);
    float lift = radians(1.0 / tan(radians(a + 7.31 / (a + 4.4))) / 60.0);
    lift *= REFRACTION_SCALE * (1.0 - h / topAltitude()) * (1.0 - smoothstep(12.0, 25.0, alt));
    float trueAlt = radians(alt) - lift;
    vec3 horizontal = normalize(dir - up * mu);
    return horizontal * cos(trueAlt) + up * sin(trueAlt);
}

// --- Sun -------------------------------------------------------------------------------------------------------

// Limb darkening, linear law per channel: the limb is darker and redder than the centre, because blue light
// comes from hotter, deeper layers that are only seen face-on. Normalized so the disc keeps the sun's illuminance.
const vec3 SUN_LIMB_U = vec3(0.50, 0.62, 0.78);

vec3 sunDisc(vec3 dir, float pix) {
    vec3 L = frame.sunDir.xyz;
    float cosR = frame.sunIllum.w;
    float c = dot(dir, L);
    if (c < cosR - 4.0 * pix * pix) return vec3(0.0);  // well outside (cos difference ~ angle^2 / 2 near the edge)
    float sinR = sqrt(max(1.0 - cosR * cosR, 1e-12));
    float r = length(dir - L * c) / sinR;  // 0 at the centre, 1 at the limb
    float coverage = clamp((1.0 - r) * sinR / pix + 0.5, 0.0, 1.0);
    if (coverage <= 0.0 || c < 0.0) return vec3(0.0);
    float mu = sqrt(max(1.0 - r * r, 0.0));
    vec3 limb = (1.0 - SUN_LIMB_U * (1.0 - mu)) / (1.0 - SUN_LIMB_U / 3.0);
    float solidAngle = 2.0 * PI * (1.0 - cosR);
    return frame.sunIllum.rgb / solidAngle * limb * coverage;
}

// The bright aureole hugging the sun: forward Mie scattering is sharper than the sky-view LUT can resolve, so its
// narrow core is added here. Scales with the haze along the view and the sunlight reaching the camera.
vec3 sunAureole(vec3 dir) {
    float c = dot(dir, frame.sunDir.xyz);
    if (c < 0.99) return vec3(0.0);
    float h = max(frame.atmoRadii.z, 0.0);
    float mu = max(dot(dir, normalize(frame.cameraPos.xyz)), 0.03);
    float mieDepth = frame.mie.x * frame.mie.z * exp(-h / frame.mie.z) / mu;
    vec3 sunT = sunTransmittance(h, dot(normalize(frame.cameraPos.xyz), frame.sunDir.xyz));
    float lobe = max(hgPhase(0.97, c) - hgPhase(0.97, 0.99), 0.0);
    return frame.sunIllum.rgb * sunT * mieDepth * lobe * 0.6;
}

// --- Moon ------------------------------------------------------------------------------------------------------

// Crater field at one scale: cells of 1/scale over the unit sphere, about half holding a crater. Accumulates the
// height (in moon radii), its gradient and extra albedo (fresh craters are bright).
void craterLayer(vec3 p, float scale, float seed, float weight, inout float height, inout vec3 grad,
                 inout float bright) {
    if (weight <= 0.0) return;
    vec3 g = p * scale;
    vec3 base = floor(g);
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                vec3 cell = base + vec3(x, y, z);
                vec3 hc = hash33(cell + seed);
                if (hc.x > 0.55) continue;
                vec3 centre = cell + 0.2 + 0.6 * hash33(cell + seed + 7.13);
                float radius = mix(0.18, 0.5, hc.y * hc.y);  // grid units
                vec3 d = g - centre;
                float dist = length(d);
                float t = dist / radius;
                if (t >= 1.6) continue;
                float H, dH;  // profile over t: bowl, raised rim, ejecta falling away
                if (t < 1.0) {
                    H = (t * t - 1.0) * 0.25 + 0.06;
                    dH = 0.5 * t;
                } else {
                    float u = (t - 1.0) / 0.6;
                    H = 0.06 * (1.0 - u) * (1.0 - u);
                    dH = -0.2 * (1.0 - u);
                }
                height += H * radius / scale * weight;
                grad += dH * d / max(dist, 1e-5) * weight;
                if (hc.z < 0.25) bright += 0.05 * (1.0 - smoothstep(0.7, 1.5, t)) * weight;
            }
}

// Surface at unit body-frame position p (body +z faces the planet): albedo and a bump gradient. foot is the
// pixel size in moon radii: detail smaller than a couple of pixels fades out.
void moonSurface(vec3 p, float foot, out float albedo, out vec3 grad) {
    // Maria: large dark lava plains, mostly on the near side, as on our own moon.
    float m = fbm(p * 1.3 + vec3(3.1, 7.7, 1.9), 4, 0.0) + 0.12 * p.z;
    float maria = smoothstep(0.02, 0.2, m);
    albedo = mix(0.16, 0.075, maria);
    float fine = 1.0 - smoothstep(0.02, 0.06, foot);
    albedo += 0.018 * fbm(p * 14.0 + 5.0, 3, 0.0) * fine;

    float height = 0.0, bright = 0.0;
    grad = vec3(0.0);
    craterLayer(p, 2.2, 11.0, 1.0 - smoothstep(0.15, 0.4, foot * 2.2), height, grad, bright);
    craterLayer(p, 5.0, 23.0, 1.0 - smoothstep(0.15, 0.4, foot * 5.0), height, grad, bright);
    craterLayer(p, 11.0, 37.0, 1.0 - smoothstep(0.15, 0.4, foot * 11.0), height, grad, bright);
    // Craters punched into the maria show the brighter rock below.
    albedo += bright * mix(1.0, 1.6, maria);

    // One young crater with long bright rays across the southern near side.
    const vec3 RAY_CENTRE = normalize(vec3(-0.12, -0.55, 0.83));
    float ang = acos(clamp(dot(p, RAY_CENTRE), -1.0, 1.0));
    if (ang < 1.2) {
        vec3 t1 = normalize(cross(RAY_CENTRE, vec3(0.0, 0.0, 1.0)));
        vec3 t2 = cross(RAY_CENTRE, t1);
        vec3 q = p - RAY_CENTRE * dot(p, RAY_CENTRE);
        float az = atan(dot(q, t2), dot(q, t1));
        float streak = gradientNoise(vec3(cos(az) * 5.0, sin(az) * 5.0, 0.5), 0.0) * 0.5 + 0.5;
        float rays = smoothstep(0.55, 0.85, streak) * exp(-ang / 0.35) * smoothstep(0.03, 0.06, ang);
        albedo += 0.07 * rays + 0.08 * (1.0 - smoothstep(0.02, 0.05, ang));
    }
}

// The moon over direction dir: its radiance (sunlit side by phase, faint earthshine on the dark side) and how much
// of the pixel it covers, which hides the stars and the sun behind it.
vec3 moonDisc(vec3 dir, float pix, out float coverage) {
    coverage = 0.0;
    vec3 M = frame.moonDir.xyz;
    float cosR = frame.moonDir.w;
    float c = dot(dir, M);
    if (c < cosR - 4.0 * pix * pix || c < 0.0) return vec3(0.0);
    float sinR = sqrt(max(1.0 - cosR * cosR, 1e-12));
    vec3 q = (dir - M * c) / sinR;  // offset on the disc, in moon radii
    float r = length(q);
    coverage = clamp((1.0 - r) * sinR / pix + 0.5, 0.0, 1.0);
    if (coverage <= 0.0) return vec3(0.0);
    q *= min(1.0, 0.999 / max(r, 1e-6));  // the anti-aliased rim reuses the limb's normal
    vec3 n = q - M * sqrt(max(1.0 - dot(q, q), 0.0));  // planet-local normal of the visible hemisphere

    mat3 toBody = transpose(mat3(frame.moonRow[0].xyz, frame.moonRow[1].xyz, frame.moonRow[2].xyz));
    vec3 nb = toBody * n;
    float albedo;
    vec3 gradB;
    moonSurface(nb, pix / sinR, albedo, gradB);
    vec3 grad = transpose(toBody) * gradB;
    vec3 ns = normalize(n - 0.8 * (grad - n * dot(grad, n)));

    // Lommel-Seeliger (dusty regolith): no limb darkening, so the full moon looks flat, as the real one does.
    vec3 Ls = frame.moonSunDir.xyz;
    float mu0 = max(dot(ns, Ls), 0.0);
    float muV = max(dot(ns, -dir), 0.0);
    float lit = min(2.0 * mu0 / max(mu0 + muV, 1e-3), 1.6) * smoothstep(-0.03, 0.04, dot(n, Ls));
    float phaseAngle = acos(clamp(dot(Ls, -dir), -1.0, 1.0));
    float opposition = 1.0 + 0.35 * exp(-phaseAngle / 0.08);  // the surge right at full moon
    vec3 sunlit = frame.moonTint.rgb * lit * opposition;
    // Earthshine: sunlight off the planet, from the camera's side, strongest around new moon.
    float shine = frame.moonIllum.w * (0.3 + 0.7 * max(dot(n, -M), 0.0));
    return frame.sunIllum.rgb / PI * albedo * (sunlit + shine);
}

// --- Stars and the Milky Way ------------------------------------------------------------------------------------

// Pixel-sized stars in one grid of cells over the cube-mapped celestial sphere. Each cell holds at most one star
// (probability `density`, raised by `bandBoost` along the Milky Way). Peak radiance is drawn from a power law, so
// faint stars vastly outnumber bright ones. sigma is the gaussian footprint (angle).
vec3 starLayer(vec3 d, float cells, float density, float bandBoost, float band, float peak, float power, float seed,
               float sigma, float twinkleAmount, float t) {
    vec3 a = abs(d);
    int face;
    vec2 uv;
    float m;
    if (a.x >= a.y && a.x >= a.z) { face = d.x > 0.0 ? 0 : 1; uv = d.yz; m = a.x; }
    else if (a.y >= a.z) { face = d.y > 0.0 ? 2 : 3; uv = d.xz; m = a.y; }
    else { face = d.z > 0.0 ? 4 : 5; uv = d.xy; m = a.z; }
    uv /= m;
    vec2 g = (uv * 0.5 + 0.5) * cells;
    vec2 base = floor(g);
    float dens = density + bandBoost * band;
    float invTwoSigma2 = 1.0 / (2.0 * sigma * sigma);
    // Flux-preserving: the footprint's peak drops as it widens (normalized to a 0.8e-3 rad reference footprint).
    float norm = (0.8e-3 * 0.8e-3) / (sigma * sigma);
    vec3 sum = vec3(0.0);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            vec2 cell = base + vec2(x, y);
            if (any(lessThan(cell, vec2(0.0))) || any(greaterThanEqual(cell, vec2(cells)))) continue;
            vec3 h = hash33(vec3(cell, float(face) * 17.0 + seed));
            if (h.z > dens) continue;
            vec2 suv = (cell + 0.15 + 0.7 * h.xy) / cells * 2.0 - 1.0;
            vec3 s;
            if (face < 2) s = vec3(face == 0 ? 1.0 : -1.0, suv.x, suv.y);
            else if (face < 4) s = vec3(suv.x, face == 2 ? 1.0 : -1.0, suv.y);
            else s = vec3(suv.x, suv.y, face == 4 ? 1.0 : -1.0);
            s = normalize(s);
            vec3 diff = d - s;
            float w = exp(-dot(diff, diff) * invTwoSigma2);
            if (w < 1e-3) continue;
            vec3 h2 = hash33(vec3(cell.yx, float(face) * 5.3 + seed + 91.0));
            float brightness = peak * pow(h2.x, power);
            // Colour by temperature: mostly white, some blue, more yellow-orange among the faint ones.
            vec3 col = h2.y < 0.15 ? vec3(0.68, 0.78, 1.0)
                     : h2.y < 0.55 ? vec3(1.0)
                     : h2.y < 0.85 ? vec3(1.0, 0.9, 0.72)
                                   : vec3(1.0, 0.72, 0.48);
            float twinkle = 1.0 + twinkleAmount * sin(t * (7.0 + 9.0 * h2.z) + h2.z * 40.0) *
                                                  sin(t * (3.1 + 5.0 * h2.x) + h2.y * 30.0);
            sum += col * brightness * w * norm * max(twinkle, 0.0);
        }
    return sum;
}

// A fixed galactic plane in the celestial frame: pole and the direction of the bright core.
const vec3 GALACTIC_POLE = normalize(vec3(0.42, 0.62, -0.66));
const vec3 GALACTIC_CORE = normalize(cross(GALACTIC_POLE, vec3(0.0, 0.0, 1.0)));

float milkyWayBand(vec3 c) {
    float lat = dot(c, GALACTIC_POLE);
    return exp(-lat * lat / (2.0 * 0.15 * 0.15));
}

// Faint diffuse light of the galaxy: a band of patchy star clouds, brightest toward the core, split by dark dust.
vec3 milkyWay(vec3 c, float band) {
    if (band < 0.02) return vec3(0.0);
    float lat = dot(c, GALACTIC_POLE);
    float core = exp(-(1.0 - dot(c, GALACTIC_CORE)) * 3.0);
    float clouds = fbm(c * 5.0 + 2.7, 4, 0.0) * 0.5 + 0.5;
    float dust = smoothstep(0.45, 0.75, fbm(c * 8.0 + vec3(9.1, 1.3, 4.4), 4, 0.0) * 0.5 + 0.5);
    float rift = exp(-lat * lat / (2.0 * 0.045 * 0.045));  // the dust lane along the middle
    float intensity = band * (0.35 + 0.9 * clouds * clouds) * (1.0 + 2.5 * core) * (1.0 - 0.8 * dust * (0.3 + 0.7 * rift));
    vec3 col = mix(vec3(0.72, 0.8, 1.0), vec3(1.0, 0.86, 0.68), core);
    return col * intensity * 0.0022;
}

// All the stars along camera-relative direction dir (celestial direction c), with the Milky Way.
vec3 starField(vec3 dir, vec3 c, vec3 up, float pix) {
    float t = frame.skyParams.x;
    float band = milkyWayBand(c);
    // Scintillation: more turbulent air to look through near the horizon.
    float lowness = 1.0 - clamp(dot(dir, up), 0.0, 1.0);
    float twinkle = 0.12 + 0.7 * lowness * lowness * lowness;
    float sigma = max(0.6 * pix, 2.5e-4);
    vec3 stars = starLayer(c, 40.0, 0.07, 0.0, band, 0.9, 3.0, 1.0, sigma, twinkle, t)     // the few bright ones
               + starLayer(c, 110.0, 0.22, 0.25, band, 0.09, 4.0, 2.0, sigma, twinkle, t)  // the many faint ones
               + starLayer(c, 260.0, 0.03, 0.6, band, 0.03, 2.0, 3.0, sigma, twinkle, t);  // dust of the band
    return (stars + milkyWay(c, band)) * frame.skyParams.y;
}

// --- Meteors -------------------------------------------------------------------------------------------------

// Each meteor is a head moving along a great-circle arc with a fading tail behind it; fireballs are wider and
// flare before they burn out.
vec3 meteorRadiance(vec3 dir, float pix) {
    vec3 sum = vec3(0.0);
    int count = int(frame.skyParams.w);
    for (int i = 0; i < count; ++i) {
        vec4 a = frame.meteors[2 * i];
        vec4 b = frame.meteors[2 * i + 1];
        vec3 s = a.xyz, e = b.xyz;
        float p = a.w, bright = b.w;
        float cosTotal = clamp(dot(s, e), -1.0, 1.0);
        float total = acos(cosTotal);
        vec3 t = normalize(e - s * cosTotal);
        vec3 nrm = cross(s, t);
        float off = dot(dir, nrm);
        bool fireball = bright > 1.5;
        float width = pix * (fireball ? 1.4 : 0.75);
        if (abs(off) > width * 4.0) continue;
        float along = atan(dot(dir, t), dot(dir, s));
        float travel = 1.0 - pow(1.0 - p, 1.3);  // slows a little as it burns
        float head = total * travel;
        float tailLen = total * mix(0.15, 0.45, travel);
        float behind = head - along;  // > 0 behind the head
        if (behind < -width * 4.0 || behind > tailLen + width * 4.0) continue;
        float across = exp(-off * off / (2.0 * width * width));
        float headGlow = exp(-behind * behind / (2.0 * width * width * 2.0));
        float tail = behind <= 0.0 ? headGlow : pow(clamp(1.0 - behind / tailLen, 0.0, 1.0), 2.2);
        float life = smoothstep(0.0, 0.12, p) * (1.0 - smoothstep(0.7, 1.0, p));
        if (fireball) life *= 1.0 + 2.5 * exp(-pow((p - 0.78) / 0.07, 2.0));
        vec3 headCol = fireball ? vec3(0.75, 1.0, 0.8) : vec3(0.9, 1.0, 0.92);
        vec3 tailCol = vec3(1.0, 0.72, 0.42);
        sum += bright * life * across * (headCol * headGlow * 1.6 + tailCol * tail * 0.6);
    }
    return sum * 0.35;
}
