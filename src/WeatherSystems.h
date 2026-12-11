#pragma once

#include <glm/glm.hpp>

#include <array>
#include <cstdint>

class WorldMap;
struct FrameUniforms;

// The large-scale circulation the weather rides on.
//
// Zonal wind bands (the Coriolis effect on the planet's spin): from south to north the polar easterlies,
// the westerlies, the trade winds (one band for both hemispheres, centred on the thermal equator, which follows
// the season), the westerlies again and the polar easterlies. Each band turns rigidly about the spin axis (+y)
// at its own rate, so cloud fields never shear apart inside a band; the shaders blend the two neighbouring bands'
// fields across each boundary (common.glsl bandCoord). Cloud cells and weather fronts turn at different rates.
//
// Storm systems: a pool of cyclones that are born, move, peak and die. Tropical cyclones form over warm seas
// at low latitudes, drift west with the trades and recurve poleward, with an eye and spiral rain bands;
// extratropical lows form in the westerlies and travel east. They turn counter-clockwise in the north and
// clockwise in the south. weather.comp twists the weather around them.
class WeatherSystems {
public:
    static constexpr int kBands = 5;
    static constexpr int kMaxCyclones = 8;

    explicit WeatherSystems(uint32_t seed);

    // Advances the bands and the storms. sinDeclination: the season (sin of the sun's declination).
    // hurricane: keep a tropical cyclone over the camera (Weather::Override::Hurricane).
    void update(double dt, float sinDeclination, const WorldMap& map, const glm::dvec3& cameraDir, bool hurricane);

    // cloudBands, frontBands, bandEdges, cyclones, cycloneShape and weatherExtra.z.
    void fill(FrameUniforms& u) const;

    // Wind near the ground at a planet direction: a tangent vector (planet frame), blocks per second.
    glm::dvec3 windAt(const glm::dvec3& dir) const;

private:
    struct Cyclone {
        bool alive = false;
        bool tropical = false;
        bool forced = false;  // the debug hurricane
        glm::dvec3 dir{0.0, 1.0, 0.0};
        double radius = 0.1;  // radians
        double eye = 0.0;     // radians
        double age = 0.0, life = 1.0;
        double peak = 1.0;    // intensity at its height, 0..1
        double spin = 0.0;    // radians turned so far
        double intensity() const;
    };

    double random();  // 0..1
    void spawn(Cyclone& c, const WorldMap& map, bool allowTropical);
    double bandCoord(double y) const;  // as common.glsl

    uint64_t rng_;
    std::array<double, kBands> cloudAngle_{}, frontAngle_{};
    std::array<double, 4> edges_{};  // sin(latitude) of the band boundaries
    std::array<Cyclone, kMaxCyclones> cyclones_{};
    bool seeded_ = false;
};
