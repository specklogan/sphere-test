#include "Water.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace water {
namespace {

// Long swells: fixed directions spread over the sphere, wavelengths with no simple ratios between them.
struct Swell {
    glm::dvec3 dir;
    double wavelength, amplitude, chop;
};
const Swell kSwells[kSwellCount] = {
    {{0.62, 0.21, 0.75}, 34.0, 0.20, 0.12},
    {{-0.35, 0.80, 0.48}, 26.3, 0.16, 0.11},
    {{0.71, -0.55, 0.43}, 19.7, 0.12, 0.11},
    {{-0.80, -0.20, 0.56}, 15.1, 0.09, 0.10},
};

// Wind sea: per slot, wavelengths and turn away from the wind (radians). The two slots differ slightly so the
// sea changes character a little when the wind turns.
const double kSlotWavelength[2][kSlotWaves] = {
    {13.1, 9.7, 7.3, 5.4, 4.0, 2.9},
    {12.2, 9.0, 6.8, 5.0, 3.7, 2.7},
};
const double kSlotTurn[2][kSlotWaves] = {
    {0.0, 0.45, -0.6, 0.9, -0.3, 1.1},
    {0.2, -0.5, 0.7, -0.95, 0.35, -1.15},
};

constexpr double kGravity = 9.8;
// Total Gerstner chop is kept below 1 so the surface never folds over itself (back faces, dark streaks).
constexpr double kMaxTotalChop = 0.7;
// Storms are capped at this total amplitude: the mesh and the shallow damping are made for about this much.
constexpr double kMaxTotalAmplitude = 1.3;
constexpr double kSpeedScale = 0.85;
// The wind must turn this far from the active slot before the sea turns with it.
constexpr double kTurnThreshold = 0.45;  // radians (~26 degrees)
constexpr double kSlotFadeRate = 1.0 / 14.0;  // per second
constexpr double kWindSmoothing = 20.0;       // seconds

double wavenumber(const Wave& w) { return glm::two_pi<double>() / w.wavelength; }
double angularSpeed(const Wave& w) { return std::sqrt(kGravity * wavenumber(w)) * kSpeedScale; }

glm::dvec3 tangentOf(const glm::dvec3& v, const glm::dvec3& up) { return v - up * glm::dot(v, up); }

// Per-wave amplitude scale at a planet direction. A wave pointing straight up has no surface effect and
// would read as a long, slow slosh, so each wave is weighted by its squared tangential length, and the set
// is renormalised to keep the total amplitude the same everywhere.
void tangentScales(const Wave* waves, const glm::dvec3& up, double out[kWaveCount]) {
    double total = 0.0, weighted = 0.0;
    for (int n = 0; n < kWaveCount; ++n) {
        const glm::dvec3 t = tangentOf(waves[n].dir, up);
        out[n] = glm::dot(t, t);
        total += waves[n].amplitude;
        weighted += waves[n].amplitude * out[n];
    }
    const double norm = std::min(total / std::max(weighted, 1e-6), 2.0);
    for (int n = 0; n < kWaveCount; ++n) out[n] *= norm;
}

}  // namespace

Sea::Sea() {
    for (int n = 0; n < kSwellCount; ++n)
        waves_[n] = {glm::normalize(kSwells[n].dir), kSwells[n].wavelength, kSwells[n].amplitude, kSwells[n].chop};
    for (int s = 0; s < 2; ++s)
        for (int i = 0; i < kSlotWaves; ++i)
            waves_[kSwellCount + s * kSlotWaves + i] = {glm::dvec3(1.0, 0.0, 0.0), kSlotWavelength[s][i], 0.0, 0.0};
    // Until the first update: a breeze along a fixed direction, aimed in the +z hemisphere's tangent.
    aimSlot(0, glm::dvec3(0.0, 0.0, 1.0), glm::dvec3(1.0, 0.0, 0.0));
    aimSlot(1, glm::dvec3(0.0, 0.0, 1.0), glm::dvec3(0.0, 1.0, 0.0));
    rebuild();
}

void Sea::aimSlot(int slot, const glm::dvec3& up, const glm::dvec3& dir) {
    slotDir_[slot] = dir;
    const glm::dvec3 side = glm::cross(up, dir);
    for (int i = 0; i < kSlotWaves; ++i) {
        const double a = kSlotTurn[slot][i];
        waves_[kSwellCount + slot * kSlotWaves + i].dir = glm::normalize(dir * std::cos(a) + side * std::sin(a));
    }
}

void Sea::update(double dt, const glm::dvec3& camPos, const glm::dvec3& windTangent, double wind01) {
    dt = std::clamp(dt, 0.0, 0.5);
    const glm::dvec3 up = glm::normalize(camPos);
    const glm::dvec3 wt = tangentOf(windTangent, up);
    if (glm::length(wt) > 0.2) windDir_ = glm::normalize(wt);
    else windDir_ = glm::normalize(tangentOf(windDir_, up) + 1e-9 * glm::cross(up, glm::dvec3(0.0, 0.0, 1.0)));

    wind01 = std::clamp(wind01, 0.0, 1.0);
    if (!started_) {
        // First frame: start at the current sea, no build-up.
        started_ = true;
        wind01_ = wind01;
        active_ = 0;
        slotWeight_[0] = 1.0;
        slotWeight_[1] = 0.0;
        aimSlot(0, up, windDir_);
    } else {
        // The weather at the camera takes a few frames to arrive: follow it quickly at first, then slowly.
        age_ += dt;
        const double smoothing = age_ < 5.0 ? 0.5 : kWindSmoothing;
        wind01_ += (wind01 - wind01_) * (1.0 - std::exp(-dt / smoothing));
        // How well the active slot still fits the wind here (it may be far behind us on the sphere, too).
        const glm::dvec3 activeT = tangentOf(slotDir_[active_], up);
        const double fit = glm::length(activeT) > 0.5 ? glm::dot(glm::normalize(activeT), windDir_) : -1.0;
        const int other = 1 - active_;
        if (fit < std::cos(kTurnThreshold) && slotWeight_[other] <= 0.0) {
            aimSlot(other, up, windDir_);  // invisible: its waves are at zero amplitude
            active_ = other;
        }
        for (int s = 0; s < 2; ++s) {
            const double target = s == active_ ? 1.0 : 0.0;
            const double step = kSlotFadeRate * dt;
            slotWeight_[s] = slotWeight_[s] < target ? std::min(target, slotWeight_[s] + step)
                                                     : std::max(target, slotWeight_[s] - step);
        }
    }
    rebuild();
}

void Sea::rebuild() {
    const double w = wind01_;
    // Swells grow a little with the wind (a storm's swell), much less than the wind sea.
    const double swellScale = 0.7 + 1.3 * w;
    for (int n = 0; n < kSwellCount; ++n) {
        waves_[n].amplitude = kSwells[n].amplitude * swellScale;
        waves_[n].chop = kSwells[n].chop * (0.8 + 0.5 * w);
    }
    // Wind sea: steepness grows with the wind and the spectrum peak moves to longer waves (fetch-limited sea).
    // Waves longer than the peak die off fast; shorter ones keep the same steepness (amplitude ~ wavelength).
    const double steep = 0.0035 + 0.011 * w;
    const double peak = 5.0 + 11.0 * w;
    for (int s = 0; s < 2; ++s) {
        // Smooth fade, so the crossfade between slots has no visible start or end.
        const double sw = slotWeight_[s] * slotWeight_[s] * (3.0 - 2.0 * slotWeight_[s]);
        for (int i = 0; i < kSlotWaves; ++i) {
            Wave& wave = waves_[kSwellCount + s * kSlotWaves + i];
            const double x = wave.wavelength / peak;
            const double spectrum = x <= 1.0 ? 1.0 : std::exp(-3.0 * (x - 1.0) * (x - 1.0));
            const double c = std::cos(kSlotTurn[s][i]);
            const double spread = 0.4 + 0.6 * c * c;  // cos^2 spreading about the wind
            wave.amplitude = sw * steep * wave.wavelength * spectrum * spread;
            const double k = glm::two_pi<double>() / wave.wavelength;
            wave.chop = std::min(1.8 * k * wave.amplitude, 0.16);
        }
    }
    double total = 0.0;
    for (const Wave& wave : waves_) total += wave.amplitude;
    if (total > kMaxTotalAmplitude)
        for (Wave& wave : waves_) wave.amplitude *= kMaxTotalAmplitude / total;
}

WaterUniforms makeUniforms(const Sea& sea, const glm::dvec3& camPos, double time) {
    WaterUniforms u{};
    const Wave* waves = sea.waves();
    double scale[kWaveCount];
    tangentScales(waves, glm::normalize(camPos), scale);

    double totalChop = 0.0;
    for (int n = 0; n < kWaveCount; ++n) totalChop += waves[n].chop * scale[n];
    const double chopScale = std::min(1.0, kMaxTotalChop / std::max(totalChop, 1e-6));

    double totalAmplitude = 0.0;
    for (int n = 0; n < kWaveCount; ++n) {
        const Wave& w = waves[n];
        const double k = wavenumber(w);
        const double phase = std::fmod(k * glm::dot(w.dir, camPos) - angularSpeed(w) * time, glm::two_pi<double>());
        const double amplitude = w.amplitude * scale[n];
        u.waves[2 * n] = glm::vec4(glm::vec3(w.dir), static_cast<float>(k));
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
    const glm::dvec3 gu = eu / glm::dot(eu, eu), gv = ev / glm::dot(ev, ev);
    u.basisU = glm::vec4(glm::vec3(gu), static_cast<float>(std::fmod(lp.u, kUvPeriod)));
    u.basisV = glm::vec4(glm::vec3(gv), static_cast<float>(std::fmod(lp.v, kUvPeriod)));

    u.params = glm::vec4(static_cast<float>(std::fmod(time, 3600.0)), 0.0f, 0.0f, static_cast<float>(totalAmplitude));
    u.extra = glm::vec4(static_cast<float>(planet::kRadius), 0.0f, 0.0f, 0.0f);
    glm::dvec2 windUv(glm::dot(sea.windDir(), gu), glm::dot(sea.windDir(), gv));
    windUv = glm::length(windUv) > 1e-9 ? glm::normalize(windUv) : glm::dvec2(1.0, 0.0);
    u.wind = glm::vec4(glm::vec2(windUv), static_cast<float>(sea.wind01()), 0.0f);
    return u;
}

double shallowFade(double waterDepth) {
    const double x = std::clamp((waterDepth - 0.25) / (3.0 - 0.25), 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}

double waveHeight(const Sea& sea, const glm::dvec3& p, double time, double waterDepth) {
    const Wave* waves = sea.waves();
    double scale[kWaveCount];
    tangentScales(waves, glm::normalize(p), scale);
    double h = 0.0;
    for (int n = 0; n < kWaveCount; ++n) {
        const Wave& w = waves[n];
        if (w.amplitude <= 0.0) continue;
        // Same resolvability fade as waveLodFade() in common.glsl.
        const double fade = std::clamp(w.wavelength / kMinGeometryWavelength - 1.0, 0.0, 1.0);
        if (fade <= 0.0) continue;
        const double theta = wavenumber(w) * glm::dot(w.dir, p) - angularSpeed(w) * time;
        h += w.amplitude * scale[n] * fade * std::sin(theta);
    }
    return h * shallowFade(waterDepth);
}

bool pointUnderwater(const Sea& sea, const Terrain& terrain, const glm::dvec3& p, double time, double* depthBelow,
                     bool* cave) {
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
        top = waveHeight(sea, p, time, seaDepth);
    } else {
        int k = cell + 1;
        while (k < 0 && isWater(blockAt(k))) ++k;
        top = k == 0 ? waveHeight(sea, p, time, seaDepth) : static_cast<double>(k);
        if (cave) *cave = k != 0 && cell < h;  // a pool inside the ground, not connected to the sea surface
    }
    if (depthBelow) *depthBelow = top - lp.k;
    return lp.k < top;
}

}  // namespace water
