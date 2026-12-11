#include "WeatherSystems.h"

#include "Atmosphere.h"
#include "Planet.h"
#include "Renderer.h"
#include "WorldMap.h"

#include <algorithm>
#include <cmath>

namespace atmo = atmosphere;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
constexpr double kCloudRadius = planet::kRadius + 0.5 * (atmo::kCloudBase + atmo::kCloudTop);

// Band order: S polar, S westerlies, trades, N westerlies, N polar. Eastward speed at the cloud layer (blocks per
// second; negative = westward) and the latitude it is measured at (each band turns rigidly, so this sets its rate).
constexpr std::array<double, WeatherSystems::kBands> kBandSpeed{-5.0, 15.0, -8.0, 15.0, -5.0};
constexpr std::array<double, WeatherSystems::kBands> kBandLatitude{-75.0, -45.0, 0.0, 45.0, 75.0};
constexpr double kFrontShare = 0.3;    // weather fronts move at this share of the cloud cells' speed
constexpr double kSurfaceShare = 0.4;  // wind near the ground, against the cloud layer's
constexpr double kItczShift = 0.35;    // band boundaries follow the sun's declination by this share

double smooth(double e0, double e1, double x) {
    const double t = std::clamp((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

glm::dvec3 eastOf(const glm::dvec3& d) {
    const glm::dvec3 e(d.z, 0.0, -d.x);  // +y x d: the direction the spin carries the surface
    const double l = glm::length(e);
    return l > 1e-9 ? e / l : glm::dvec3(1.0, 0.0, 0.0);
}

glm::dvec3 fromLatLon(double lat, double lon) {
    return {std::cos(lat) * std::cos(lon), std::sin(lat), std::cos(lat) * std::sin(lon)};
}

}  // namespace

double WeatherSystems::Cyclone::intensity() const {
    if (!alive) return 0.0;
    const double f = age / life;
    return peak * smooth(0.0, 0.25, f) * (1.0 - smooth(0.7, 1.0, f));
}

WeatherSystems::WeatherSystems(uint32_t seed) : rng_(0x9E3779B97F4A7C15ull ^ (uint64_t(seed) * 0xD1B54A32D192ED03ull)) {
    edges_ = {std::sin(-60.0 * kDeg), std::sin(-30.0 * kDeg), std::sin(30.0 * kDeg), std::sin(60.0 * kDeg)};
    // Start the bands at different turns, so the band boundaries do not line the cells up at t = 0.
    for (int b = 0; b < kBands; ++b) {
        cloudAngle_[b] = random() * 2.0 * kPi;
        frontAngle_[b] = random() * 2.0 * kPi;
    }
}

double WeatherSystems::random() {
    // splitmix64
    uint64_t z = (rng_ += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return double(z >> 11) * (1.0 / 9007199254740992.0);
}

double WeatherSystems::bandCoord(double y) const {
    constexpr double W = 0.03;
    double c = 0.0;
    for (double e : edges_) c += smooth(e - W, e + W, y);
    return c;
}

void WeatherSystems::spawn(Cyclone& c, const WorldMap& map, bool allowTropical) {
    c = Cyclone{};
    const double hemisphere = random() < 0.5 ? -1.0 : 1.0;
    if (allowTropical && random() < 0.4) {
        // A warm sea in the tropics, away from the equator (no Coriolis there to spin it up).
        for (int attempt = 0; attempt < 24; ++attempt) {
            const glm::dvec3 d = fromLatLon(hemisphere * (8.0 + 12.0 * random()) * kDeg, random() * 2.0 * kPi);
            const WorldMap::Sample s = map.sample(d);
            if (s.continent < -0.2f && s.temp0 > 23.0f) {
                c.alive = true;
                c.tropical = true;
                c.dir = d;
                c.radius = (3500.0 + 2000.0 * random()) / kCloudRadius;
                c.eye = c.radius * (0.07 + 0.03 * random());
                c.life = 1800.0 + 1200.0 * random();
                c.peak = 0.75 + 0.25 * random();
                return;
            }
        }
    }
    c.alive = true;
    c.dir = fromLatLon(hemisphere * (40.0 + 25.0 * random()) * kDeg, random() * 2.0 * kPi);
    c.radius = (7000.0 + 4000.0 * random()) / kCloudRadius;
    c.life = 1500.0 + 900.0 * random();
    c.peak = 0.55 + 0.35 * random();
}

void WeatherSystems::update(double dt, float sinDeclination, const WorldMap& map, const glm::dvec3& cameraDir,
                            bool hurricane) {
    dt = std::clamp(dt, 0.0, 1.0);
    // Bands: rigid turns about +y, at the rate that gives each band its speed at its own latitude.
    for (int b = 0; b < kBands; ++b) {
        const double omega = kBandSpeed[b] / (kCloudRadius * std::cos(kBandLatitude[b] * kDeg));
        cloudAngle_[b] = std::fmod(cloudAngle_[b] + omega * dt, 2.0 * kPi);
        frontAngle_[b] = std::fmod(frontAngle_[b] + omega * kFrontShare * dt, 2.0 * kPi);
    }
    const double shift = std::asin(std::clamp(double(sinDeclination), -1.0, 1.0)) * kItczShift;
    const double lats[4] = {-60.0 * kDeg, -30.0 * kDeg, 30.0 * kDeg, 60.0 * kDeg};
    for (int i = 0; i < 4; ++i) edges_[i] = std::sin(lats[i] + shift);

    // Storms. The first update fills the pool at random stages of life, so the planet starts with weather.
    if (!seeded_) {
        for (Cyclone& c : cyclones_) {
            if (random() < 0.25) continue;  // a few free slots
            spawn(c, map, true);
            c.age = random() * c.life * 0.8;
        }
        seeded_ = true;
    }
    // The debug hurricane: a tropical cyclone at its height over the camera (re-centred if the camera leaves it).
    Cyclone* forced = nullptr;
    for (Cyclone& c : cyclones_)
        if (c.alive && c.forced) forced = &c;
    if (hurricane) {
        if (!forced) {
            forced = &cyclones_[0];
            *forced = Cyclone{};
            forced->alive = forced->tropical = forced->forced = true;
            forced->radius = 4500.0 / kCloudRadius;
            forced->eye = forced->radius * 0.08;
            forced->life = 1e9;
            forced->peak = 1.0;
            forced->dir = cameraDir;
        }
        forced->age = forced->life * 0.5;
        if (glm::dot(forced->dir, cameraDir) < std::cos(forced->radius * 1.2)) forced->dir = cameraDir;
    } else if (forced) {
        forced->forced = false;  // let it die out over a few minutes
        forced->life = 400.0;
        forced->age = 0.6 * forced->life;
    }

    for (Cyclone& c : cyclones_) {
        if (!c.alive) {
            // About one new system per few minutes per free slot.
            if (random() < dt / 240.0) spawn(c, map, true);
            continue;
        }
        if (!c.forced) c.age += dt;
        if (c.age >= c.life) {
            c.alive = false;
            continue;
        }
        const double north = c.dir.y >= 0.0 ? 1.0 : -1.0;
        const double f = c.age / c.life;
        double ve, vn;  // blocks per second, east and poleward
        if (c.tropical) {
            // West with the trades, then recurving poleward and east into the westerlies.
            const double recurve = smooth(0.35, 0.85, f);
            ve = -6.0 * (1.0 - recurve) + 7.0 * recurve;
            vn = 1.0 + 5.0 * recurve;
            // Landfall: a tropical cyclone loses its warm sea and dies within minutes.
            if (!c.forced && map.sample(c.dir).continent > 0.3f) c.age = std::max(c.age, c.life * 0.7) + dt * 4.0;
        } else {
            ve = 11.0;
            vn = 1.2;
        }
        if (c.forced) ve = vn = 0.0;
        const glm::dvec3 east = eastOf(c.dir);
        const glm::dvec3 northDir = glm::cross(c.dir, east);
        c.dir = glm::normalize(c.dir + (east * ve + northDir * vn * north) * (dt / kCloudRadius));
        c.spin += dt * (c.tropical ? 0.0016 : 0.0008) * c.intensity();
    }
}

void WeatherSystems::fill(FrameUniforms& u) const {
    for (int b = 0; b < kBands; ++b) {
        float* cloud = &u.cloudBands[b >> 1][(b & 1) * 2];
        cloud[0] = static_cast<float>(std::cos(cloudAngle_[b]));
        cloud[1] = static_cast<float>(std::sin(cloudAngle_[b]));
        float* front = &u.frontBands[b >> 1][(b & 1) * 2];
        front[0] = static_cast<float>(std::cos(frontAngle_[b]));
        front[1] = static_cast<float>(std::sin(frontAngle_[b]));
    }
    u.bandEdges = glm::vec4(float(edges_[0]), float(edges_[1]), float(edges_[2]), float(edges_[3]));
    int n = 0;
    for (const Cyclone& c : cyclones_) {
        const double strength = c.intensity();
        if (strength <= 0.01) continue;
        const float sign = c.dir.y >= 0.0 ? 1.0f : -1.0f;
        u.cyclones[n] = glm::vec4(glm::vec3(c.dir), sign * static_cast<float>(strength));
        u.cycloneShape[n] = glm::vec4(float(c.radius), float(c.eye), c.tropical ? 1.0f : 0.0f,
                                      static_cast<float>(std::fmod(c.spin, 2.0 * kPi * 64.0)));
        ++n;
    }
    u.weatherExtra.z = static_cast<float>(n);
}

glm::dvec3 WeatherSystems::windAt(const glm::dvec3& dir) const {
    const glm::dvec3 east = eastOf(dir);
    const glm::dvec3 north = glm::cross(dir, east);
    // The band's flow (blended across the boundaries like the shaders' fields); the trades also blow towards
    // the equator, the westerlies a little poleward.
    const double bc = bandCoord(dir.y);
    const int b = std::min(static_cast<int>(bc), kBands - 1);
    const double k = bc - b;
    const double coslat = std::sqrt(std::max(0.0, 1.0 - dir.y * dir.y));
    auto bandEast = [&](int i) {
        return kBandSpeed[i] * coslat / std::cos(kBandLatitude[i] * kDeg);
    };
    double ve = bandEast(b);
    if (k > 0.0 && b + 1 < kBands) ve += (bandEast(b + 1) - ve) * k;
    const double hemisphere = dir.y >= 0.0 ? 1.0 : -1.0;
    const double vn = (b == 2 ? -0.35 * std::abs(ve) : 0.15 * std::abs(ve)) * hemisphere;
    glm::dvec3 wind = (east * ve + north * vn) * kSurfaceShare;

    // Cyclones: winds circling the centre (counter-clockwise in the north), strongest at the eyewall, with some
    // inflow.
    for (const Cyclone& c : cyclones_) {
        const double strength = c.intensity();
        if (strength <= 0.01) continue;
        const double cosd = glm::dot(dir, c.dir);
        if (cosd < std::cos(c.radius * 3.0)) continue;
        const double d = std::acos(std::clamp(cosd, -1.0, 1.0)) / c.radius;  // in radii
        const double rmax = c.tropical ? std::max(c.eye / c.radius, 0.05) * 1.3 : 0.35;
        const double profile = d < rmax ? d / rmax : std::pow(rmax / d, 0.6) * std::exp(-0.25 * d * d);
        const double vmax = c.tropical ? 30.0 : 14.0;
        glm::dvec3 around = glm::cross(c.dir, dir);
        const double len = glm::length(around);
        if (len < 1e-9) continue;
        around /= len;
        const glm::dvec3 inward = glm::cross(dir, around);  // towards the centre
        const double sign = c.dir.y >= 0.0 ? 1.0 : -1.0;
        wind += (around * sign + inward * 0.25) * (vmax * strength * profile);
    }
    return wind;
}
