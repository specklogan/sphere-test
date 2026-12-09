#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

class WorldMap;

// Weather: clouds and precipitation that follow the climate (WorldMap) and drift with large weather systems.
//
// The GPU does the per-texel work (shaders/weather.comp): from a static climate cubemap built here once
// (precipitation, sea-level temperature, macro elevation, land), and slowly drifting and evolving front noise,
// it writes a weather cubemap in the planet frame: cloud coverage, cloud type, precipitation rate and the share
// of it that falls as snow (from the surface temperature, with a seasonal swing). The clouds, their shadows,
// rain curtains and the rain/snow particles all read that cubemap.
//
// The CPU only gets the weather at the camera back from the GPU (a couple of frames late) and smooths it; that
// drives the ambient dimming under overcast skies, the rain haze and whether the precipitation pass runs.
class Weather {
public:
    // Debug: WORLDTHING_WEATHER = clear | cloudy | rain | storm | snow forces the weather everywhere.
    enum class Override : int { None = 0, Clear, Cloudy, Rain, Storm, Snow };

    static constexpr int kClimateSize = 128;  // climate cubemap texels per face edge

    Weather();

    // RGBA8 texels of the climate cubemap, 6 faces of kClimateSize^2 in Vulkan's cube face order:
    // r = precipitation 0..1, g = sea-level temperature (-45..45 C -> 0..1), b = macro elevation (0..800 blocks
    // -> 0..1, sea floor 0), a = land.
    static std::vector<uint8_t> buildClimateCube(const WorldMap& map);

    // Feeds the GPU's reading at the camera (coverage, type, precipitation, snow; w < 0: none yet).
    void update(double dt, const glm::vec4& probe);

    // Smoothed weather at the camera: x = coverage, y = precipitation rate, z = snow fraction, w = cloud type.
    glm::vec4 local() const { return local_; }
    Override override() const { return override_; }

private:
    Override override_ = Override::None;
    glm::vec4 local_{0.3f, 0.0f, 0.0f, 0.0f};
    bool primed_ = false;
};
