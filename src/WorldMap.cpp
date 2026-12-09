#include "WorldMap.h"

#include "Terrain.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace {

double smoothstep(double e0, double e1, double x) {
    const double t = std::clamp((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Runs fn(n) for n in [0, count) on every hardware thread.
template <typename Fn>
void parallelFor(int count, Fn fn) {
    const unsigned threads = std::max(1u, std::min(std::thread::hardware_concurrency(), 32u));
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back([&] {
            for (int n; (n = next.fetch_add(1)) < count;) fn(n);
        });
    for (std::thread& t : pool) t.join();
}

// Piecewise-linear table over |latitude| in degrees, every 10 degrees from 0 to 90.
double latitudeTable(const double (&table)[10], double latDeg) {
    const double x = std::clamp(std::abs(latDeg) / 10.0, 0.0, 9.0);
    const int i = std::min(static_cast<int>(x), 8);
    return table[i] + (table[i + 1] - table[i]) * (x - i);
}

constexpr double kDeg = 57.29577951308232;

}  // namespace

WorldMap::WorldMap(const Terrain& terrain, uint32_t seed) : terrain_(terrain), seed_(seed) {
    const auto t0 = std::chrono::steady_clock::now();

    // Calibrate the continents: the threshold on the raw continent noise that leaves kOceanFraction of the
    // surface below sea level once the mountains and plateaus are added (judged by the macro elevation).
    // Evenly spread samples: a Fibonacci sphere.
    constexpr int kSamples = 40000;
    std::vector<double> raw(kSamples), belt(kSamples), plateau(kSamples), corner(kSamples);
    parallelFor(kSamples / 500, [&](int chunk) {
        for (int n = chunk * 500; n < (chunk + 1) * 500; ++n) {
            const double y = 1.0 - 2.0 * (n + 0.5) / kSamples;
            const double r = std::sqrt(1.0 - y * y);
            const double a = n * 2.399963229728653;
            const glm::dvec3 p = glm::dvec3(std::cos(a) * r, y, std::sin(a) * r) * planet::kRadius;
            raw[n] = continentRaw(p);
            corner[n] = cornerPenalty(p / planet::kRadius);
            belt[n] = terrain_.beltNoise(p);
            plateau[n] = terrain_.plateauNoise(p);
        }
    });
    double mean = 0.0, sq = 0.0;
    for (double c : raw) mean += c;
    mean /= kSamples;
    for (double c : raw) sq += (c - mean) * (c - mean);
    sigma_ = std::sqrt(sq / kSamples);
    double lo = mean - 4.0 * sigma_, hi = mean + 4.0 * sigma_;
    for (int it = 0; it < 40; ++it) {
        const double mid = 0.5 * (lo + hi);
        int below = 0;
        for (int n = 0; n < kSamples; ++n)
            below += macroElevation((raw[n] - mid) / sigma_ - corner[n], belt[n], 0.0, plateau[n]) < 0.0;
        // More sea than wanted: lower the threshold (more of the noise counts as land).
        if (static_cast<double>(below) / kSamples > kOceanFraction) hi = mid;
        else lo = mid;
    }
    threshold_ = 0.5 * (lo + hi);

    const size_t total = size_t(6) * kVerts * kVerts;
    for (auto* f : {&continent_, &belt_, &hilly_, &plateau_, &mesa_, &macro_, &temp0_, &precip_}) f->assign(total, 0.0f);
    parallelFor(6 * kVerts, [&](int row) { computeShape(row); });
    parallelFor(6 * kVerts, [&](int row) { computeClimate(row); });

    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("[worldmap] %d x %d per face, continent threshold %.3f (sigma %.3f), %.0f ms\n", kGrid, kGrid,
                threshold_, sigma_, ms);
}

double WorldMap::continentRaw(const glm::dvec3& p) const {
    // A few large continents: low-frequency noise, domain-warped so coasts and shapes are irregular, plus a
    // weaker mid-frequency term for peninsulas, island chains and ragged coastlines.
    const glm::dvec3 q = p / 26000.0;
    const glm::dvec3 warp(terrain_.fbm(q + glm::dvec3(3.1, -7.7, 1.3), 3), terrain_.fbm(q + glm::dvec3(-11.2, 4.4, 8.8), 3),
                          terrain_.fbm(q + glm::dvec3(6.6, 13.5, -5.1), 3));
    return terrain_.fbm(q + warp * 0.9 + glm::dvec3(41.0, -17.0, 23.0), 5) +
           0.32 * terrain_.fbm(p / 7000.0 + glm::dvec3(-91.0, 33.0, 57.0), 4);
}

double WorldMap::cornerPenalty(const glm::dvec3& dir) {
    // Grid shear at a point: grid lines meet at 90 - asin(sin a * sin b) degrees, with a, b the equal-angle face
    // coordinates (0 at the face centre, +-45 degrees at its edges). 0 at face centres and edge midpoints, 30
    // degrees at the cube corners.
    const glm::dvec3 a = glm::abs(dir);
    const double m = std::max(a.x, std::max(a.y, a.z));
    const double x = a.x == m ? a.y : a.x;
    const double y = a.z == m ? a.y : a.z;
    const double sinShear = (x / std::hypot(m, x)) * (y / std::hypot(m, y));
    return kCornerSeaDepth * smoothstep(kCornerShearStart, kCornerShearFull, sinShear);
}

double WorldMap::beltMask(double belt, double continent) {
    // Long, narrow ranges along the zero set of the belt noise, on land and the shelves around it.
    return smoothstep(0.85, 0.97, 1.0 - std::abs(belt)) * smoothstep(-0.6, 0.25, continent);
}

double WorldMap::baseElevation(double s) {
    // Coastal lowlands rising to interior uplands; at sea the continental shelf, slope and abyssal plain.
    // (The quick first rise keeps the strip of land barely above the sea, the beaches, narrow.)
    if (s >= 0.0) return 1.0 + 5.0 * smoothstep(0.0, 0.05, s) + 30.0 * smoothstep(0.05, 0.7, s) + 75.0 * smoothstep(0.7, 2.2, s);
    return 1.0 - 31.0 * smoothstep(0.0, -0.12, s) - 190.0 * smoothstep(-0.12, -0.5, s) - 50.0 * smoothstep(-0.5, -1.6, s);
}

double WorldMap::macroElevation(double s, double belt, double /*hilly*/, double plateau) {
    double h = baseElevation(s) + kMountainHeight * beltMask(belt, s) * kRidgedMean;
    h += plateauHeight(plateau, s);
    return compressPeaks(h);
}

double WorldMap::plateauHeight(double plateau, double s) {
    return 85.0 * smoothstep(0.20, 0.30, plateau) * smoothstep(0.3, 0.8, s);
}

double WorldMap::temperatureAt(const glm::dvec3& dir, double s) const {
    // Zonal annual means of an Earth-like planet (23.5 degree tilt), degrees C by latitude.
    static constexpr double kTemp[10] = {27.0, 26.5, 24.0, 19.5, 12.5, 5.5, -1.5, -10.0, -19.0, -26.0};
    const double lat = std::asin(std::clamp(dir.y, -1.0, 1.0)) * kDeg;
    const double sin2 = std::sin(lat / kDeg) * std::sin(lat / kDeg);
    double t = latitudeTable(kTemp, lat);
    // The sea evens temperatures out: milder at sea and on coasts, harsher winters deep inland at high latitudes.
    t += s < 0.0 ? 3.0 * sin2 : -6.0 * smoothstep(0.3, 1.6, s) * sin2;
    const glm::dvec3 p = dir * planet::kRadius;
    t += terrain_.fbm(p / 12000.0 + glm::dvec3(-211.0, 47.0, 93.0), 3) * 6.0;
    return t;
}

double WorldMap::precipitationAt(const glm::dvec3& dir, double s, double macro) const {
    // Wet at the equator (rising air), dry under the subtropical highs (the desert belts near 25-30 degrees),
    // wet again in the westerlies, dry at the poles.
    static constexpr double kPrecip[10] = {0.92, 0.78, 0.36, 0.22, 0.48, 0.62, 0.58, 0.40, 0.26, 0.18};
    const double lat = std::asin(std::clamp(dir.y, -1.0, 1.0)) * kDeg;
    double p = latitudeTable(kPrecip, lat);
    const glm::dvec3 pos = dir * planet::kRadius;
    p += terrain_.fbm(pos / 7000.0 + glm::dvec3(129.0, -301.0, 17.0), 3) * 0.24;
    if (s < 0.0) return std::clamp(p, 0.0, 1.0);

    // Prevailing winds: easterly trades below 30 degrees and polar easterlies above 60, westerlies between.
    // East is the direction the surface turns (about +y).
    glm::dvec3 east = glm::cross(glm::dvec3(0.0, 1.0, 0.0), dir);
    if (glm::dot(east, east) < 1e-8) return std::clamp(p * 0.6, 0.0, 1.0);
    east = glm::normalize(east);
    const double absLat = std::abs(lat);
    const double upwindSign = (absLat < 30.0 || absLat > 60.0) ? 1.0 : -1.0;

    // Moisture comes in from the sea upwind; mountains upwind wring it out first (rain shadow), and air forced
    // up a windward slope rains more.
    constexpr double kDist[4] = {1500.0, 4000.0, 9000.0, 16000.0};
    constexpr double kWeight[4] = {0.4, 0.3, 0.2, 0.1};
    double seaUpwind = 0.0, barrier = 0.0, nearMacro = macro;
    for (int n = 0; n < 4; ++n) {
        const glm::dvec3 d = glm::normalize(dir + east * (upwindSign * kDist[n] / planet::kRadius));
        // Only the shape fields: the climate fields are still being written by other threads.
        const planet::LatticePos lp = planet::worldToLattice(d);
        const double upMacro = lookup(macro_, lp.face, lp.u, lp.v);
        if (lookup(continent_, lp.face, lp.u, lp.v) < 0.0f) seaUpwind += kWeight[n];
        barrier = std::max(barrier, upMacro);
        if (n == 0) nearMacro = upMacro;
    }
    // Upwind sea keeps coasts wet; a long fetch over land dries the interior (plus a little from inland distance).
    p *= 0.55 + 0.6 * seaUpwind;
    p *= 1.0 - 0.3 * smoothstep(0.4, 1.8, s);
    const double shadow = smoothstep(60.0, 320.0, barrier - std::max(macro, 0.0) * 0.7);
    p *= 1.0 - 0.7 * shadow;
    p += 0.15 * smoothstep(40.0, 250.0, macro - nearMacro);
    return std::clamp(p, 0.0, 1.0);
}

void WorldMap::computeShape(int row) {
    const int face = row / kVerts, y = row % kVerts;
    for (int x = 0; x < kVerts; ++x) {
        const glm::dvec3 dir = vertexDir(face, x, y);
        const glm::dvec3 p = dir * planet::kRadius;
        const size_t i = index(face, x, y);
        const double s = (continentRaw(p) - threshold_) / sigma_ - cornerPenalty(dir);
        continent_[i] = static_cast<float>(s);
        belt_[i] = static_cast<float>(terrain_.beltNoise(p));
        hilly_[i] = static_cast<float>(terrain_.fbm(p / 9000.0 + glm::dvec3(77.0, 12.0, -40.0), 2));
        plateau_[i] = static_cast<float>(terrain_.plateauNoise(p));
        // The climate fields (mesa included) are taken at a warped point, so biome borders wander.
        const glm::dvec3 wp = terrain_.climateDir(dir) * planet::kRadius;
        mesa_[i] = static_cast<float>(terrain_.fbm(wp / 8000.0 + glm::dvec3(-61.0, 29.0, 140.0), 2));
        macro_[i] = static_cast<float>(macroElevation(s, belt_[i], hilly_[i], plateau_[i]));
    }
}

void WorldMap::computeClimate(int row) {
    const int face = row / kVerts, y = row % kVerts;
    for (int x = 0; x < kVerts; ++x) {
        // At a warped point (see Terrain::climateDir), so biome borders wander instead of following the grid.
        const glm::dvec3 dir = terrain_.climateDir(vertexDir(face, x, y));
        const size_t i = index(face, x, y);
        const planet::LatticePos lp = planet::worldToLattice(dir);
        const double continent = lookup(continent_, lp.face, lp.u, lp.v);
        temp0_[i] = static_cast<float>(temperatureAt(dir, continent));
        precip_[i] = static_cast<float>(precipitationAt(dir, continent, lookup(macro_, lp.face, lp.u, lp.v)));
    }
}

float WorldMap::lookup(const std::vector<float>& f, int face, double u, double v) const {
    const double gx = std::clamp(u / kCell + kPad, 0.0, kVerts - 1.000001);
    const double gy = std::clamp(v / kCell + kPad, 0.0, kVerts - 1.000001);
    const int x = static_cast<int>(gx), y = static_cast<int>(gy);
    const float fx = static_cast<float>(gx - x), fy = static_cast<float>(gy - y);
    const size_t i = index(face, x, y);
    const float a = f[i] + (f[i + 1] - f[i]) * fx;
    const float b = f[i + kVerts] + (f[i + kVerts + 1] - f[i + kVerts]) * fx;
    return a + (b - a) * fy;
}

WorldMap::Sample WorldMap::sample(int face, double u, double v) const {
    const double gx = std::clamp(u / kCell + kPad, 0.0, kVerts - 1.000001);
    const double gy = std::clamp(v / kCell + kPad, 0.0, kVerts - 1.000001);
    const int x = static_cast<int>(gx), y = static_cast<int>(gy);
    const float fx = static_cast<float>(gx - x), fy = static_cast<float>(gy - y);
    const size_t i = index(face, x, y);
    auto bilerp = [&](const std::vector<float>& f) {
        const float a = f[i] + (f[i + 1] - f[i]) * fx;
        const float b = f[i + kVerts] + (f[i + kVerts + 1] - f[i + kVerts]) * fx;
        return a + (b - a) * fy;
    };
    return {bilerp(continent_), bilerp(belt_), bilerp(hilly_), bilerp(plateau_),
            bilerp(mesa_),      bilerp(macro_), bilerp(temp0_), bilerp(precip_)};
}

WorldMap::Sample WorldMap::sample(const glm::dvec3& dir) const {
    const planet::LatticePos lp = planet::worldToLattice(dir);
    return sample(lp.face, lp.u, lp.v);
}
