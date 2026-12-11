// Cloud layer: a spherical shell between cloudShell.x and cloudShell.y altitude. Requires atmosphere.glsl.
//
// Where clouds are, and what kind, comes from the weather cubemap (weather.comp: the climate plus fronts and
// storm systems), looked up in the planet frame. Their cells come from a second cubemap of puffy noise (r = cells,
// g = small-scale type variation, b = fibrous cirrus streaks), carried by the zonal wind bands (cloudCells) so the
// cells drift through the weather without seams, east in the westerlies and west in the trades and polar
// easterlies. A tiling 3D noise erodes the edges. The shadow lookup uses the same fields, so shadows line up with
// the clouds on every LOD level and from orbit.
//
// Cloud families along the type axis (weather.g): 0 stratus / stratocumulus (a low, thin, flat deck that closes
// into a sheet) .. 0.35 fair-weather cumulus (flat bases, rounded tops) .. 0.65 congestus .. 1 cumulonimbus (the
// full shell, with an anvil spreading at the top). Precipitating cloud hangs down to the shell's base; heavy rain
// from low-type cloud is nimbostratus, a thick, dark, uniform sheet.

vec3 toCloudFrame(vec3 p) {
    return vec3(dot(frame.windRow[0].xyz, p), dot(frame.windRow[1].xyz, p), dot(frame.windRow[2].xyz, p));
}

float cloudBase() { return frame.cloudShell.x; }
float cloudTop() { return frame.cloudShell.y; }

// Fair-weather clouds start this far up the shell (0..1); rain clouds reach down to its base.
const float FAIR_BASE01 = 0.2;  // (atmosphere::kCloudFairBase - kCloudBase) / (kCloudTop - kCloudBase)

// The cell cubemap at planet-local p: turned back by p's wind band (and blended with the next band across a
// boundary), then by the slow global drift. q: p in the cloud field's frame (its main band's).
vec4 cloudCellsQ(vec3 p, float lod, out vec3 q) {
    float bc = bandCoord(p.y / length(p));
    int i = int(bc);
    float k = bc - float(i);
    q = toCloudFrame(unturn(p, cloudBandCS(i)));
    vec4 c = textureLod(cloudCoverage, q, lod);
    if (k > 0.002) c = mix(c, textureLod(cloudCoverage, toCloudFrame(unturn(p, cloudBandCS(i + 1))), lod), k);
    return c;
}
vec4 cloudCells(vec3 p, float lod) {
    vec3 q;
    return cloudCellsQ(p, lod, q);
}

// Coverage the cells see: precipitating cloud closes up into a sheet (nimbostratus, a storm's anvil).
float effectiveCoverage(vec4 weather) {
    // The cells' noise bunches around its middle: lift the curve so coverage 0.5 covers about half the sky.
    float c = 1.0 - pow(1.0 - clamp(weather.r, 0.0, 1.0), 1.8);
    return clamp(c + weather.b * 0.3, 0.0, 1.0);
}

// Cell noise -> density for coverage cov and a column whose shape profile at this height is `profile` (0..1).
float coverageDensity(float noise, float cov, float profile) {
    cov *= profile;
    return clamp((noise - (1.0 - cov)) / max(cov, 1e-3), 0.0, 1.0);
}

// How much of a flat deck (stratus) a cloud type is.
float stratusness(float type) { return 1.0 - smoothstep(0.08, 0.3, type); }

// Base of the cloud over the shell (0..1): decks hang low, cumulus starts higher, rain clouds reach the base.
// Weather::rainCloudBase mirrors this.
float profileBase(float type, float rain) {
    return mix(0.03, FAIR_BASE01, smoothstep(0.1, 0.3, type)) * (1.0 - rain);
}

// Vertical profile over the shell (h01 0..1): soft base, tops whose height depends on the cloud type (flat for
// decks, rounded for heaped cloud), thick sheets in steady rain.
float heightProfile(float h01, float type, float rain) {
    float base = profileBase(type, rain);
    float topH = type < 0.3 ? mix(base + 0.12, 0.45, type / 0.3) : mix(0.45, 1.0, (type - 0.3) / 0.7);
    topH = mix(topH, max(topH, 0.62), rain * (1.0 - smoothstep(0.5, 0.8, type)));  // nimbostratus
    float rounding = mix(0.3, 0.5, smoothstep(0.1, 0.4, type));
    return smoothstep(base, base + 0.05, h01) * (1.0 - smoothstep(mix(topH, base, rounding), topH, h01));
}

// A cumulonimbus's anvil: cloud spreading out under the top of the shell (0..1).
float anvil(float h01, float type) {
    return smoothstep(0.82, 0.97, type) * smoothstep(0.74, 0.86, h01) * (1.0 - smoothstep(0.95, 1.0, h01));
}

// Density (0..1) at planet-local position p with altitude h. lod picks the cell noise mip; detail adds erosion.
// weather: the weather cube at p (pass it in when it is already known).
float cloudDensityW(vec3 p, float h, float lod, bool detail, vec4 weather) {
    float h01 = (h - cloudBase()) / (cloudTop() - cloudBase());
    if (h01 <= 0.0 || h01 >= 1.0 || weather.r < 0.02) return 0.0;
    vec3 q;
    vec4 c = cloudCellsQ(p, lod, q);
    float type = clamp(weather.g + (c.g - 0.5) * 0.3, 0.0, 1.0);
    float st = stratusness(type);
    float a = anvil(h01, type);
    // Decks soften their cells into a sheet; anvils spread over the gaps between the towers.
    float noise = mix(c.r, 0.3 + 0.7 * c.r, st);
    float cov = min(1.0, effectiveCoverage(weather) + st * 0.15 + a * 0.35);
    float profile = max(heightProfile(h01, type, clamp(weather.b * 2.0, 0.0, 1.0)), a);
    float d = coverageDensity(noise, cov, profile);
    // Saturated coverage closes the gaps between the cells: an overcast sheet (nimbostratus, a storm's core).
    d = max(d, profile * smoothstep(0.88, 1.0, cov) * (0.35 + 0.4 * c.r));
    if (d <= 0.0 || !detail) return d;
    float n = textureLod(cloudDetail, q * frame.cloudParams.y + vec3(0.0, frame.cloudParams.x, 0.0), 0.0).r;
    // Erode most at the thin edges and the base; dense cores keep their shape. Decks stay smooth, anvils fray.
    float erosion = mix(0.55, 0.3, h01) * (1.0 - n) * mix(1.0, 0.45, st) * (1.0 + 0.3 * a);
    return clamp((d - erosion) / (1.0 - erosion * 0.5), 0.0, 1.0);
}

vec4 weatherAtPoint(vec3 p) { return textureLod(weatherCube, p, 0.0); }

float cloudDensity(vec3 p, float h, float lod, bool detail) {
    return cloudDensityW(p, h, lod, detail, weatherAtPoint(p));
}

// 0..1: is there precipitating cloud above planet-local p (any altitude: only the direction counts)? Rain and
// snow fall from the cloud cells, not the gaps between them. w: the weather cube at p.
float precipColumn(vec3 p, vec4 w) {
    if (w.b <= 0.0) return 0.0;
    float d = coverageDensity(cloudCells(p, 2.0).r, effectiveCoverage(w), 1.0);
    return smoothstep(0.02, 0.25, d);
}

// Altitude of the base of the cloud precipitation falls from, for weather w.
float rainCloudBase(vec4 w) {
    return cloudBase() + profileBase(w.g, clamp(w.b * 2.0, 0.0, 1.0)) * (cloudTop() - cloudBase());
}

// Fraction of direct light from direction L (sun or moon) that gets through the clouds to planet-local point p
// (below the layer). One lookup of each field where the beam crosses the layer, from blurred mips for soft edges.
float cloudShadow(vec3 p, vec3 L) {
    if (frame.cloudParams.w < 0.5) return 1.0;
    float r = length(p);
    float h = r - groundRadius();
    float mu = dot(p, L) / r;
    if (mu <= 0.0) return 1.0;  // light below the horizon: no direct light to shadow
    float hMid = mix(cloudBase(), cloudTop(), 0.35);
    vec2 hit = raySphere(h, mu, hMid);
    float t = hit.x >= 0.0 ? hit.x : hit.y;
    if (t < 0.0) return 1.0;
    vec3 at = p + L * t;
    vec4 w = textureLod(weatherCube, at, 0.0);
    vec4 c = cloudCells(at, 2.0);
    float d = coverageDensity(c.r, effectiveCoverage(w), 1.0);
    float thickness = (cloudTop() - cloudBase()) * mix(0.3, 1.0, w.g) * mix(0.25, 0.45, w.b);
    float opticalDepth = frame.cloudShell.w * d * thickness / max(mu, 0.2);
    return mix(1.0, exp(-opticalDepth), frame.cloudParams.z);
}
