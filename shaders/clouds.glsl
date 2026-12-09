// Cloud layer: a spherical shell between cloudShell.x and cloudShell.y altitude. Requires atmosphere.glsl.
//
// Where clouds are, and what kind, comes from the weather cubemap (weather.comp: the climate plus drifting
// fronts), looked up in the planet frame. Their cells come from a second cubemap of puffy noise (r = cells,
// g = small-scale type variation), looked up through the slowly turning wind rotation so the cells drift
// through the weather without seams. A tiling 3D noise erodes the edges. The shadow lookup uses the same
// fields, so shadows line up with the clouds on every LOD level and from orbit.

vec3 toCloudFrame(vec3 p) {
    return vec3(dot(frame.windRow[0].xyz, p), dot(frame.windRow[1].xyz, p), dot(frame.windRow[2].xyz, p));
}

float cloudBase() { return frame.cloudShell.x; }
float cloudTop() { return frame.cloudShell.y; }

// Fair-weather clouds start this far up the shell (0..1); rain clouds reach down to its base.
const float FAIR_BASE01 = 0.2;  // (atmosphere::kCloudFairBase - kCloudBase) / (kCloudTop - kCloudBase)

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

// Vertical profile over the shell (h01 0..1): soft base (lower in rain), rounded tops whose height depends on
// the cloud type.
float heightProfile(float h01, float type, float rain) {
    float base = FAIR_BASE01 * (1.0 - rain);
    float topH = mix(0.42, 1.0, type);
    return smoothstep(base, base + 0.08, h01) * (1.0 - smoothstep(mix(base, topH, 0.5), topH, h01));
}

// Density (0..1) at planet-local position p with altitude h. lod picks the cell noise mip; detail adds erosion.
// weather: the weather cube at p (pass it in when it is already known).
float cloudDensityW(vec3 p, float h, float lod, bool detail, vec4 weather) {
    float h01 = (h - cloudBase()) / (cloudTop() - cloudBase());
    if (h01 <= 0.0 || h01 >= 1.0 || weather.r < 0.02) return 0.0;
    vec3 q = toCloudFrame(p);
    vec4 c = textureLod(cloudCoverage, q, lod);
    float type = clamp(mix(weather.g, c.g, 0.3), 0.0, 1.0);
    float d = coverageDensity(c.r, effectiveCoverage(weather), heightProfile(h01, type, clamp(weather.b * 2.0, 0.0, 1.0)));
    if (d <= 0.0 || !detail) return d;
    float n = textureLod(cloudDetail, q * frame.cloudParams.y + vec3(0.0, frame.cloudParams.x, 0.0), 0.0).r;
    // Erode most at the thin edges and the base; dense cores keep their shape.
    float erosion = mix(0.55, 0.3, h01) * (1.0 - n);
    return clamp((d - erosion) / (1.0 - erosion * 0.5), 0.0, 1.0);
}

vec4 weatherAtPoint(vec3 p) { return textureLod(weatherCube, p, 0.0); }

float cloudDensity(vec3 p, float h, float lod, bool detail) {
    return cloudDensityW(p, h, lod, detail, weatherAtPoint(p));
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
    vec4 c = textureLod(cloudCoverage, toCloudFrame(at), 2.0);
    float d = coverageDensity(c.r, effectiveCoverage(w), 1.0);
    float thickness = (cloudTop() - cloudBase()) * mix(0.3, 1.0, w.g) * mix(0.25, 0.45, w.b);
    float opticalDepth = frame.cloudShell.w * d * thickness / max(mu, 0.2);
    return mix(1.0, exp(-opticalDepth), frame.cloudParams.z);
}
