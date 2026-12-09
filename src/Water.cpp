#include "Water.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace water {
namespace {

struct Wave {
    glm::dvec3 dir;      // planet-local; only its tangential part acts on the surface
    double wavelength;   // blocks
    double amplitude;    // blocks
    double chop;         // Gerstner steepness Q * k * A: horizontal pinch towards crests
};

// Long swells first. Wavelengths step by ~1.3x with no simple ratios between them, and directions are
// spread over the sphere, so the interference pattern never visibly repeats.
const Wave kWaves[kWaveCount] = {
    {{0.62, 0.21, 0.75}, 34.0, 0.20, 0.12},
    {{-0.35, 0.80, 0.48}, 26.3, 0.16, 0.11},
    {{0.71, -0.55, 0.43}, 19.7, 0.12, 0.11},
    {{-0.80, -0.20, 0.56}, 15.1, 0.09, 0.10},
    {{0.15, 0.93, -0.33}, 11.3, 0.07, 0.10},
    {{0.48, 0.40, -0.78}, 8.9, 0.05, 0.09},
    {{-0.58, 0.62, -0.53}, 6.7, 0.035, 0.08},
    {{0.90, 0.05, -0.43}, 5.2, 0.026, 0.07},
    {{-0.20, -0.70, -0.68}, 4.1, 0.02, 0.06},
    {{0.30, -0.88, 0.36}, 3.3, 0.014, 0.05},
    {{-0.92, 0.35, 0.17}, 2.6, 0.010, 0.04},
    {{0.05, -0.30, 0.95}, 2.1, 0.007, 0.03},
};

constexpr double kGravity = 9.8;
// Total Gerstner chop is kept below 1 so the surface never folds over itself (back faces, dark streaks).
constexpr double kMaxTotalChop = 0.7;
constexpr double kSpeedScale = 0.85;

double wavenumber(const Wave& w) { return glm::two_pi<double>() / w.wavelength; }
double angularSpeed(const Wave& w) { return std::sqrt(kGravity * wavenumber(w)) * kSpeedScale; }

// Per-wave amplitude scale at a planet direction. A wave pointing straight up has no surface effect and
// would read as a long, slow slosh, so each wave is weighted by its squared tangential length, and the set
// is renormalised to keep the total amplitude the same everywhere.
void tangentScales(const glm::dvec3& up, double out[kWaveCount]) {
    double total = 0.0, weighted = 0.0;
    for (int n = 0; n < kWaveCount; ++n) {
        const glm::dvec3 d = glm::normalize(kWaves[n].dir);
        const glm::dvec3 t = d - up * glm::dot(d, up);
        out[n] = glm::dot(t, t);
        total += kWaves[n].amplitude;
        weighted += kWaves[n].amplitude * out[n];
    }
    const double norm = std::min(total / std::max(weighted, 1e-6), 2.0);
    for (int n = 0; n < kWaveCount; ++n) out[n] *= norm;
}

}  // namespace

WaterUniforms makeUniforms(const glm::dvec3& camPos, double time) {
    WaterUniforms u{};
    double scale[kWaveCount];
    tangentScales(glm::normalize(camPos), scale);

    double totalChop = 0.0;
    for (int n = 0; n < kWaveCount; ++n) totalChop += kWaves[n].chop * scale[n];
    const double chopScale = std::min(1.0, kMaxTotalChop / std::max(totalChop, 1e-6));

    double totalAmplitude = 0.0;
    for (int n = 0; n < kWaveCount; ++n) {
        const Wave& w = kWaves[n];
        const glm::dvec3 d = glm::normalize(w.dir);
        const double k = wavenumber(w);
        const double phase = std::fmod(k * glm::dot(d, camPos) - angularSpeed(w) * time, glm::two_pi<double>());
        const double amplitude = w.amplitude * scale[n];
        u.waves[2 * n] = glm::vec4(glm::vec3(d), static_cast<float>(k));
        u.waves[2 * n + 1] = glm::vec4(static_cast<float>(amplitude), 0.0f, static_cast<float>(phase),
                                       static_cast<float>(w.chop * scale[n] * chopScale));
        totalAmplitude += amplitude;
    }

    // Lattice basis at the camera: anchors caustics and foam noise to the world in block units.
    const planet::LatticePos lp = planet::worldToLattice(camPos);
    const glm::dvec3 eu = planet::latticeToWorld(lp.face, lp.u + 0.5, lp.v, 0.0) -
                          planet::latticeToWorld(lp.face, lp.u - 0.5, lp.v, 0.0);
    const glm::dvec3 ev = planet::latticeToWorld(lp.face, lp.u, lp.v + 0.5, 0.0) -
                          planet::latticeToWorld(lp.face, lp.u, lp.v - 0.5, 0.0);
    u.basisU = glm::vec4(glm::vec3(eu / glm::dot(eu, eu)), static_cast<float>(std::fmod(lp.u, kUvPeriod)));
    u.basisV = glm::vec4(glm::vec3(ev / glm::dot(ev, ev)), static_cast<float>(std::fmod(lp.v, kUvPeriod)));

    u.params = glm::vec4(static_cast<float>(std::fmod(time, 3600.0)), 0.0f, 0.0f, static_cast<float>(totalAmplitude));
    u.extra = glm::vec4(static_cast<float>(planet::kRadius), 0.0f, 0.0f, 0.0f);
    return u;
}

double shallowFade(double waterDepth) {
    const double x = std::clamp((waterDepth - 0.25) / (3.0 - 0.25), 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

double waveHeight(const glm::dvec3& p, double time, double waterDepth) {
    double scale[kWaveCount];
    tangentScales(glm::normalize(p), scale);
    double h = 0.0;
    for (int n = 0; n < kWaveCount; ++n) {
        const Wave& w = kWaves[n];
        // Same resolvability fade as waveLodFade() in common.glsl.
        const double fade = std::clamp(w.wavelength / kMinGeometryWavelength - 1.0, 0.0, 1.0);
        if (fade <= 0.0) continue;
        const double theta = wavenumber(w) * glm::dot(glm::normalize(w.dir), p) - angularSpeed(w) * time;
        h += w.amplitude * scale[n] * fade * std::sin(theta);
    }
    return h * shallowFade(waterDepth);
}

bool pointUnderwater(const Terrain& terrain, const glm::dvec3& p, double time, double* depthBelow, bool* cave) {
    if (cave) *cave = false;
    const planet::LatticePos lp = planet::worldToLattice(p);
    const planet::Column col = planet::wrapColumn(lp.face, static_cast<int>(std::floor(lp.u)),
                                                  static_cast<int>(std::floor(lp.v)));
    const int h = terrain.columnHeight(col);  // every lookup below is in this column
    auto blockAt = [&](int k) { return terrain.blockAt(col, h, k); };
    // Water above sea level (in a cave): still, up to the first layer above that is not water.
    if (const int here = static_cast<int>(std::floor(lp.k)); here >= 0 && isWater(blockAt(here))) {
        int k = here + 1;
        while (k < here + 64 && isWater(blockAt(k))) ++k;
        if (depthBelow) *depthBelow = k - lp.k;
        if (cave) *cave = here < h;
        return true;
    }
    // Otherwise above sea level only the waves can cover the point, so test the surface cell below it.
    const int cell = std::min(static_cast<int>(std::floor(lp.k)), -1);
    if (!isWater(blockAt(cell))) return false;

    // Only the sea surface (top of layer -1) moves with the waves. Deeper water may be capped by a block or air.
    // Depth of the sea in this column, for the shallow-water damping of the waves (capped: deep is deep).
    int bed = -1;
    while (bed > -8 && isWater(blockAt(bed - 1))) --bed;
    const double seaDepth = static_cast<double>(-bed);

    double top;
    if (cell == -1) {
        top = waveHeight(p, time, seaDepth);
    } else {
        int k = cell + 1;
        while (k < 0 && isWater(blockAt(k))) ++k;
        top = k == 0 ? waveHeight(p, time, seaDepth) : static_cast<double>(k);
        if (cave) *cave = k != 0 && cell < h;  // a pool inside the ground, not connected to the sea surface
    }
    if (depthBelow) *depthBelow = top - lp.k;
    return lp.k < top;
}

}  // namespace water
