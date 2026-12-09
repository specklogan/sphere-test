#pragma once

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <random>

// What the sky holds besides the atmosphere: the inertial (celestial) frame the stars are fixed in, the moon on its
// own orbit around the planet, and the occasional meteor. Everything it hands out is planet-local (the rotating
// frame the game runs in), so the stars and moon turn overhead with the planet's spin.
//
// The solar system lives in the inertial frame: the sun at the origin, the planet orbiting it in the xz plane,
// spinning about its tilted y axis. The moon orbits the planet in a plane inclined to that, tidally locked.
class SkyBodies {
public:
    static constexpr int kMaxMeteors = 4;

    // Sizes and distances, in blocks. The moon's angular radius from the surface (~0.015 rad) matches the sun's,
    // so total eclipses happen.
    static constexpr double kSunRadius = 60000.0;
    static constexpr double kMoonRadius = 7500.0;
    static constexpr double kMoonDistance = 500000.0;
    static constexpr double kMoonInclination = 0.26;  // ~15 degrees to the planet's orbit: eclipses are seasonal
    static constexpr double kMoonSynodicPeriod = 9600.0;  // seconds from full moon to full moon (8 game days)

    struct Meteor {
        glm::vec3 start{0.0f}, end{0.0f};  // planet-local unit directions (fixed in the local sky at spawn)
        float age = 0.0f, duration = 1.0f;
        float brightness = 0.0f;           // > 1: fireball
        bool alive = false;
    };

    // What the renderer needs this frame, all relative to the camera. See FrameUniforms.
    struct View {
        glm::mat3 celestialFromLocal{1.0f};  // planet-local -> inertial directions (stars)
        glm::mat3 moonBodyFromLocal{1.0f};   // planet-local -> moon body frame (its surface texture)
        glm::vec3 moonDir{0.0f};             // camera -> moon, unit
        float moonCosRadius = 1.0f;          // cos of its angular radius from the camera
        glm::vec3 moonSunDir{0.0f};          // moon -> sun, unit (lights the disc: phases)
        float moonFraction = 0.0f;           // illuminated fraction of the disc, 0 new .. 1 full
        glm::vec3 moonTint{1.0f};            // sunlight reaching the moon (dims and reddens in a lunar eclipse)
        float earthshine = 0.0f;             // planet-shine on the moon's night side, relative to full sunlight
        float sunVisible = 1.0f;             // fraction of the sun's disc not covered by the moon (solar eclipse)
    };

    // initialPhase: 0 new moon, 0.5 full, wrapping. orbitAngle: the planet's angle around the sun.
    SkyBodies(double initialPhase, double orbitAngle);

    // Advances the moon and the meteors. sunElevation: sine of the sun's altitude at the camera (meteors only
    // spawn in a dark sky); up: the camera's local up.
    void update(double dt, float sunElevation, const glm::dvec3& up);

    // planetRotation: inertial <- planet-local; planetPos: planet centre in the inertial frame; sunLocal: the sun in
    // the planet-local frame; cam: planet-local camera position.
    View view(const glm::dmat3& planetRotation, const glm::dvec3& planetPos, const glm::dvec3& sunLocal,
              const glm::dvec3& cam) const;

    const std::array<Meteor, kMaxMeteors>& meteors() const { return meteors_; }

    // The moon's position along its orbit (radians), for saving and loading. Setting it clears the meteors.
    double moonAngle() const { return moonAngle_; }
    void setMoonAngle(double angle) {
        moonAngle_ = angle;
        meteors_ = {};
    }

private:
    glm::dvec3 moonInertialOffset() const;  // moon centre relative to the planet centre, inertial frame
    void spawnMeteor(const glm::dvec3& up);

    double moonAngle_ = 0.0;  // along its orbit, radians
    std::array<Meteor, kMaxMeteors> meteors_{};
    double meteorInterval_;   // mean seconds between meteors in a dark sky
    std::mt19937 rng_{0x5eed};
};
