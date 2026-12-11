#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

class Terrain;
struct FrameUniforms;
struct WeatherProbe;

// Lightning, visual only: strikes are spawned under thunderstorms near the camera (the weather probe's storm
// cells, weather.comp's lightning potential under a cloud cell). Most are flashes inside the cloud; the rest are
// cloud-to-ground bolts: a jagged, branching channel from inside the cloud down to the ground, flashing in a few
// return strokes. A flash lights the clouds around it (cloud_composite.frag), the scene (an ambient term in the
// terrain, water, particles and haze) and the bolt itself is drawn as glowing segments (lightning.vert).
class Lightning {
public:
    explicit Lightning(uint32_t seed);

    void update(double dt, const WeatherProbe& probe, const glm::dvec3& cameraPos, const Terrain& terrain);
    // lightning, lightningAmbient, bolts and weatherExtra.w.
    void fill(FrameUniforms& u, const glm::dvec3& cameraPos) const;
    // A strike at a planet direction now (ground: a cloud-to-ground bolt, else a flash in the cloud).
    void strikeAt(const glm::dvec3& dir, const Terrain& terrain, bool ground);

private:
    struct Segment {
        glm::dvec3 a, b;  // planet-local
        float width;      // half width, blocks
        float brightness;
    };
    struct Strike {
        std::vector<Segment> segments;  // empty: a flash inside the cloud
        glm::dvec3 flash;               // where the light comes from (planet-local)
        double age = 0.0, life = 0.0;
        double strokes[4]{};
        int strokeCount = 1;
        float strength = 1.0f;
        float intensity() const;  // 0..~1.5 now
    };

    double random();  // 0..1
    void spawn(const glm::dvec3& dir, const Terrain& terrain, bool ground);
    void channel(const glm::dvec3& a, const glm::dvec3& b, int depth, float width, float brightness,
                 std::vector<Segment>& out);

    uint64_t rng_;
    std::vector<Strike> strikes_;
};
