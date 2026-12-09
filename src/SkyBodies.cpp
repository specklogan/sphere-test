#include "SkyBodies.h"

#include "Planet.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {

constexpr double kOrbitPeriod = 7200.0;  // the planet's year: must match App.cpp
// Sidereal period: the moon must gain one turn on the sun every synodic period.
constexpr double kMoonSiderealPeriod = 1.0 / (1.0 / SkyBodies::kMoonSynodicPeriod + 1.0 / kOrbitPeriod);

// Area of the intersection of two discs (radii a, b, centres d apart), on the small-angle plane.
double discOverlap(double a, double b, double d) {
    if (d >= a + b) return 0.0;
    if (d <= std::abs(a - b)) return glm::pi<double>() * std::min(a, b) * std::min(a, b);
    const double ca = std::clamp((d * d + a * a - b * b) / (2.0 * d * a), -1.0, 1.0);
    const double cb = std::clamp((d * d + b * b - a * a) / (2.0 * d * b), -1.0, 1.0);
    const double k = std::sqrt(std::max((-d + a + b) * (d + a - b) * (d - a + b) * (d + a + b), 0.0));
    return a * a * std::acos(ca) + b * b * std::acos(cb) - 0.5 * k;
}

}  // namespace

SkyBodies::SkyBodies(double initialPhase, double orbitAngle) {
    // New moon: between the planet and the sun, which is at angle orbitAngle + pi as seen from the planet.
    moonAngle_ = orbitAngle + glm::pi<double>() + glm::two_pi<double>() * initialPhase;
    const char* env = std::getenv("WORLDTHING_METEORS");  // debug: mean seconds between meteors
    meteorInterval_ = env ? std::max(std::atof(env), 0.05) : 25.0;
}

glm::dvec3 SkyBodies::moonInertialOffset() const {
    const double si = std::sin(kMoonInclination), ci = std::cos(kMoonInclination);
    return kMoonDistance * (std::cos(moonAngle_) * glm::dvec3(1.0, 0.0, 0.0) +
                            std::sin(moonAngle_) * glm::dvec3(0.0, si, ci));
}

void SkyBodies::update(double dt, float sunElevation, const glm::dvec3& up) {
    moonAngle_ = std::fmod(moonAngle_ + dt * glm::two_pi<double>() / kMoonSiderealPeriod, glm::two_pi<double>());

    for (Meteor& m : meteors_) {
        if (!m.alive) continue;
        m.age += static_cast<float>(dt);
        if (m.age >= m.duration) m.alive = false;
    }
    // A Poisson process, only while the sky is dark enough to see them.
    if (sunElevation < -0.1f) {
        std::uniform_real_distribution<double> u(0.0, 1.0);
        if (u(rng_) < dt / meteorInterval_) spawnMeteor(up);
    }
}

void SkyBodies::spawnMeteor(const glm::dvec3& up) {
    auto slot = std::find_if(meteors_.begin(), meteors_.end(), [](const Meteor& m) { return !m.alive; });
    if (slot == meteors_.end()) return;
    std::uniform_real_distribution<double> u(0.0, 1.0);
    const double pi = glm::pi<double>();

    const glm::dvec3 t1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
    const glm::dvec3 t2 = glm::cross(up, t1);
    const double elevation = glm::radians(25.0 + 45.0 * u(rng_));
    const double azimuth = 2.0 * pi * u(rng_);
    const glm::dvec3 start = std::cos(elevation) * (std::cos(azimuth) * t1 + std::sin(azimuth) * t2) +
                             std::sin(elevation) * up;

    // Mostly falling: a heading within 70 degrees of straight down the sky.
    const glm::dvec3 down = glm::normalize(-(up - start * glm::dot(up, start)));
    const glm::dvec3 side = glm::cross(start, down);
    const double heading = glm::radians(70.0) * (2.0 * u(rng_) - 1.0);
    const glm::dvec3 travel = std::cos(heading) * down + std::sin(heading) * side;

    const bool fireball = u(rng_) < 1.0 / 12.0;
    const double length = glm::radians(fireball ? 25.0 + 25.0 * u(rng_) : 8.0 + 27.0 * u(rng_));
    Meteor& m = *slot;
    m.start = glm::vec3(start);
    m.end = glm::vec3(std::cos(length) * start + std::sin(length) * travel);
    m.age = 0.0f;
    m.duration = static_cast<float>(fireball ? 1.5 + 1.0 * u(rng_) : 0.3 + 1.1 * u(rng_));
    m.brightness = static_cast<float>(fireball ? 3.0 + 3.0 * u(rng_) : 0.3 + 0.9 * u(rng_) * u(rng_));
    m.alive = true;
}

SkyBodies::View SkyBodies::view(const glm::dmat3& planetRotation, const glm::dvec3& planetPos,
                                const glm::dvec3& sunLocal, const glm::dvec3& cam) const {
    View v;
    const glm::dmat3 localFromInertial = glm::transpose(planetRotation);
    v.celestialFromLocal = glm::mat3(planetRotation);

    const glm::dvec3 offset = moonInertialOffset();
    const glm::dvec3 moonLocal = localFromInertial * offset;
    const glm::dvec3 toMoon = moonLocal - cam;
    const double moonDist = glm::length(toMoon);
    v.moonDir = glm::vec3(toMoon / moonDist);
    v.moonCosRadius = static_cast<float>(std::cos(std::asin(std::min(kMoonRadius / moonDist, 1.0))));

    // Tidally locked: body +z faces the planet, +x leads along the orbit.
    const double si = std::sin(kMoonInclination), ci = std::cos(kMoonInclination);
    const glm::dvec3 bz = -glm::normalize(offset);
    const glm::dvec3 bx = glm::normalize(-std::sin(moonAngle_) * glm::dvec3(1.0, 0.0, 0.0) +
                                         std::cos(moonAngle_) * glm::dvec3(0.0, si, ci));
    const glm::dvec3 by = glm::cross(bz, bx);
    const glm::dmat3 body(bx, by, bz);  // columns: body axes in the inertial frame
    v.moonBodyFromLocal = glm::mat3(glm::transpose(body) * planetRotation);

    // Phase.
    const glm::dvec3 moonToSun = sunLocal - moonLocal;
    v.moonSunDir = glm::vec3(glm::normalize(moonToSun));
    const double cosPhaseAngle = glm::dot(glm::normalize(moonToSun), -glm::dvec3(v.moonDir));
    v.moonFraction = static_cast<float>(0.5 * (1.0 + cosPhaseAngle));
    v.earthshine = 1.0f - v.moonFraction;  // the planet seen from the moon is in the opposite phase

    // Lunar eclipse: the moon in the planet's shadow. Umbra and penumbra radii at the moon's distance.
    const glm::dvec3 sunFromPlanet = -planetPos;
    const double sunDist = glm::length(sunFromPlanet);
    const glm::dvec3 S = sunFromPlanet / sunDist;
    const double behind = glm::dot(offset, -S);
    if (behind > 0.0) {
        const double R = planet::kRadius;
        const double axisDist = glm::length(offset + S * behind);
        const double umbra = R - behind * (kSunRadius - R) / sunDist;
        const double penumbra = R + behind * (kSunRadius + R) / sunDist;
        const double t = std::clamp((axisDist - (umbra - kMoonRadius)) / ((penumbra + kMoonRadius) - (umbra - kMoonRadius)),
                                    0.0, 1.0);
        const double lit = t * t * (3.0 - 2.0 * t);
        // In totality only light bent through the planet's atmosphere arrives: deep red.
        const glm::dvec3 blood(0.11, 0.028, 0.008);
        v.moonTint = glm::vec3(glm::mix(blood, glm::dvec3(1.0), lit));
    }

    // Solar eclipse: how much of the sun's disc the moon covers, seen from the camera.
    const glm::dvec3 toSun = sunLocal - cam;
    const double sunAngR = std::asin(std::min(kSunRadius / glm::length(toSun), 1.0));
    const double moonAngR = std::asin(std::min(kMoonRadius / moonDist, 1.0));
    const double sep = std::acos(std::clamp(glm::dot(glm::normalize(toSun), glm::dvec3(v.moonDir)), -1.0, 1.0));
    if (sep < sunAngR + moonAngR) {
        const double covered = discOverlap(sunAngR, moonAngR, sep) / (glm::pi<double>() * sunAngR * sunAngR);
        v.sunVisible = static_cast<float>(std::clamp(1.0 - covered, 0.0005, 1.0));  // the corona never goes fully dark
    }
    return v;
}
